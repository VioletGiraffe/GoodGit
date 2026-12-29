#include "commitsession.h"
#include "recentrepositories.h"
#include "settings.h"
#include "userprompts.h"
#include "writeflow.h"

#include "assert/advanced_assert.h"
#include "hash/wheathash.hpp"
#include "qtcore_helpers/displayformatting.hpp"

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QFile>
#include <QSet>
#include <QSettings>
RESTORE_COMPILER_WARNINGS

#include <utility>

namespace {

// The rows `matches` accepts, by path: a mixed selection is a no-op for the rows it rejects
template <typename Matches>
QStringList pathsWhere(const std::vector<FileEntry>& entries, Matches matches)
{
	QStringList paths;
	for (const FileEntry& entry : entries)
	{
		if (matches(entry))
			paths.push_back(entry.path);
	}
	return paths;
}

constexpr int MaxListedPathsInDialog = 20;
constexpr int DraftStoreDelayMs = 2000;

QString listedPaths(const QStringList& paths)
{
	QStringList shown = paths.mid(0, MaxListedPathsInDialog);
	if (paths.size() > shown.size())
		shown.push_back(QStringLiteral("... and %1 more").arg(paths.size() - shown.size()));
	return shown.join(QLatin1Char('\n'));
}

// A repository's draft group. The path is hashed: it is not a usable settings key. sameRepositoryPath() is
// case-insensitive, so the hash is of the lowercased path.
[[nodiscard]] QString draftGroup(const QString& repositoryPath)
{
	const QByteArray path = repositoryPath.toLower().toUtf8();
	const uint64_t hash = wheathash64(path.constData(), uint64_t(path.size()));
	return QString::fromLatin1(Settings::CommitDraftsGroupKey) + QLatin1Char('/') + QString::number(hash, 16);
}

} // namespace

CommitSession::CommitSession(std::shared_ptr<Repository> repo, FrontEnd frontEnd) :
	_repo{ std::move(repo) },
	_prompts{ frontEnd.prompts },
	_message{ frontEnd.message },
	_hints{ std::move(frontEnd.hints) },
	_moveToTrash{ std::move(frontEnd.moveToTrash) },
	_push{ _repo, frontEnd.prompts, frontEnd.pushLog },
	_diffs{ _repo, frontEnd.diffDisplay, _hints.openNestedRepository },
	_incoming{ _repo, frontEnd.activity }
{
	connect(_repo.get(), &Repository::refreshed, this, &CommitSession::takeInRefresh);
	connect(_repo.get(), &Repository::writeStateChanged, this, &CommitSession::controlsChanged);
	connect(&_files, &ChangedFiles::checksChanged, this, &CommitSession::controlsChanged);
	connect(&_push, &PushFlow::ended, &_incoming, &IncomingChecks::setDue); // the refresh after the push starts the check

	_draftTimer.setSingleShot(true);
	_draftTimer.setInterval(DraftStoreDelayMs);
	connect(&_draftTimer, &QTimer::timeout, this, &CommitSession::saveDraft);
}

void CommitSession::takeInRefresh()
{
	emit rowsAboutToChange();
	_files.setEntries(_repo->files(), _repo->state().mergeCommitRequired());
	RecentRepositories::setSubmodules(*_repo); // the only place the recent list learns a repository's submodules
	_diffs.readChangeSet();
	_incoming.refreshTaken();
	emit refreshed();

	if (!_stateWasRead && _repo->state().known())
	{
		_stateWasRead = true;
		restoreDraftIfParentUnchanged();
	}

	// A draft is restored only onto the commit stored with it. Also stores a message typed before the first state was read.
	if (_keepsDraftStored && _repo->state().known() && _parentOfStoredDraft != _repo->state().headSha)
		storeDraftSoon();
}

void CommitSession::messageEdited()
{
	_keepsDraftStored = true;
	storeDraftSoon();
}

void CommitSession::storeDraftSoon()
{
	if (!_draftTimer.isActive())
		_draftTimer.start();
}

void CommitSession::saveDraft()
{
	if (!_stateWasRead)
		return; // no parent sha was ever read here: an unreadable repository must not drop the stored draft

	_parentOfStoredDraft = _repo->state().headSha;
	QSettings settings;
	const QString group = draftGroup(_repo->path());
	const QString message = _message.message();
	if (message.trimmed().isEmpty())
	{
		if (std::exchange(_storedDraftIsOwn, false))
			settings.remove(group);
		return;
	}

	settings.beginGroup(group);
	settings.setValue(Settings::CommitDraftMessageKey, message);
	// May be stale: a stale sha only means the next session finds no match
	settings.setValue(Settings::CommitDraftParentShaKey, _repo->state().headSha);
	_storedDraftIsOwn = true;
}

void CommitSession::restoreDraftIfParentUnchanged()
{
	if (!_message.message().isEmpty())
		return; // typed into while that refresh was still running

	QSettings settings;
	settings.beginGroup(draftGroup(_repo->path()));
	const QString message = settings.value(Settings::CommitDraftMessageKey).toString();
	// A group that is not there reads as an empty sha, the same value an unborn repository stores
	if (message.isEmpty() || settings.value(Settings::CommitDraftParentShaKey).toString() != _repo->state().headSha)
		return;

	_message.setMessage(message);
	_storedDraftIsOwn = true;
}

CommitHeader CommitSession::header() const
{
	return commitHeader(_repo->name(), _repo->state(), _incoming.lastOutcome());
}

CommitStrips CommitSession::strips() const
{
	return commitStrips(_repo->state(), _files.unresolvedConflictPaths().size(), _hints);
}

CommitControls CommitSession::controls() const
{
	return commitControls(_repo->state(), _files, _message.message().trimmed().isEmpty(),
		{ .mutation = _repo->mutationInFlight(), .push = _repo->pushInFlight() });
}

bool CommitSession::canActOnList() const
{
	return !_repo->mutationInFlight() && _repo->state().known();
}

bool CommitSession::canDiscard() const
{
	return canActOnList() && !_repo->state().operationInProgress() && !_discardPlanInFlight;
}

bool CommitSession::holdsWrite() const
{
	return _repo->mutationHeldBy(this) || _push.running();
}

Vcs::Answer<void> CommitSession::mutationDone(const QString& errorTitle)
{
	return [this, errorTitle](std::expected<void, QString> result) {
		_repo->endMutation();
		if (!result)
			showError(errorTitle, result.error());
		_repo->refresh();
	};
}

void CommitSession::continueOperation()
{
	if (_repo->writeInFlight())
		return;

	// No confirmation: continuing is what the operation is waiting for, and it destroys nothing.
	// The command may open the user's editor, so the mutation can stay in flight for as long as that is up.
	_repo->beginMutation(this);
	_repo->continueOperation(mutationDone(tr("Continue failed")));
}

void CommitSession::continueOperationInTerminal(RunInTerminal runInTerminal)
{
	if (_repo->writeInFlight())
		return;

	_repo->beginMutation(this);
	const QString message = _message.message();
	_repo->planContinue(message, [this, message, runInTerminal = std::move(runInTerminal)](const std::expected<ContinuePlan, QString>& plan) {
		if (!plan)
		{
			_repo->endMutation();
			showError(tr("Continue failed"), plan.error());
			_repo->refresh();
			return;
		}

		saveDraft(); // The timer that stores it does not run while a program has the terminal
		std::expected<int, QString> exitCode = 0;
		if (plan->commit)
		{
			exitCode = runInTerminal(plan->commit->program, plan->commit->arguments, _repo->path());
			if (exitCode == 0 && _message.message() == message)
				_message.setMessage({});
		}
		if (exitCode == 0)
			exitCode = runInTerminal(plan->next.program, plan->next.arguments, _repo->path());

		_repo->endMutation();
		if (!exitCode) // a program that ran has reported its own failure in the terminal
			showError(tr("Continue failed"), exitCode.error());
		_repo->refresh();
	});
}

void CommitSession::abortOperation()
{
	if (_repo->writeInFlight())
		return;

	const RepoOp op = _repo->state().op;
	const OperationHint hint = _repo->state().opHint; // copied: a refresh may land in the dialog's event loop
	assert_and_return_r(op != RepoOp::None, ); // the action is disabled without one

	const bool bisect = op == RepoOp::Bisect;
	const QString title = bisect ? tr("End the bisect?") : tr("Abort the %1?").arg(hint.name);

	// Ending a bisect loses nothing, but only git returns to the pre-bisect branch: hg's reset leaves the
	// working directory where the bisect left it
	QString text;
	if (bisect)
		text = _repo->kind() == VcsKind::Git
			? tr("The bisect session ends, and the branch that was checked out before it started is checked out again.")
			: tr("The bisect session ends. The working directory stays on the revision the bisect left it at.");
	else if (!hint.abortRewinds)
		text = tr("The steps it has not reached yet are dropped. What it has already committed stays where it is, "
				  "and ending it here does not undo that.");
	else
		text = tr("The repository goes back to where it was before the operation started, and every conflict "
				  "resolution goes with it.\n\nA change that was already uncommitted when the operation began may "
				  "not survive either.");

	const Repository::StateStamp stamp = _repo->stateStamp();
	const auto answer = _prompts.ask(title, text, { bisect ? tr("End bisect") : tr("Abort") });
	if (answer != 0 || stateMovedSince(_prompts, *_repo, stamp) || blockedByWriteInFlight())
		return;

	_repo->beginMutation(this);
	_repo->abortOperation(mutationDone(tr("Abort failed")));
}

void CommitSession::addToIndex(const std::vector<FileEntry>& selection)
{
	const QStringList paths = pathsWhere(selection,
		[](const FileEntry& entry) { return !entry.isSubmodule && entry.type == ChangeType::Untracked && !entry.isUntrackedRepository; });
	if (paths.isEmpty() || blockedByMutationInFlight())
		return;
	_repo->beginMutation(this);
	_repo->addToIndex(paths, mutationDone(tr("Add failed")));
}

void CommitSession::markResolved(const std::vector<FileEntry>& selection)
{
	const QStringList paths = pathsWhere(selection,
		[](const FileEntry& entry) { return entry.type == ChangeType::Conflicted; });
	if (paths.isEmpty() || blockedByMutationInFlight())
		return;
	_repo->beginMutation(this);
	_repo->markResolved(paths, mutationDone(tr("Failed to mark resolved")));
}

void CommitSession::unAdd(const std::vector<FileEntry>& selection)
{
	const QStringList paths = pathsWhere(selection,
		[](const FileEntry& entry) { return !entry.isSubmodule && entry.type == ChangeType::Added; });
	if (paths.isEmpty() || blockedByMutationInFlight())
		return;
	_repo->beginMutation(this);
	_repo->unAdd(paths, mutationDone(tr("Un-add failed")));
}

void CommitSession::addPatternToIgnoreFile(const IgnorePattern& pattern)
{
	if (blockedByMutationInFlight())
		return;

	QFile file{ QDir{ _repo->path() }.filePath(_repo->ignoreFileName()) };
	if (!file.open(QIODevice::ReadWrite)) // read too: the backend places the pattern by the existing content
	{
		_prompts.notice(tr("Failed to update %1").arg(_repo->ignoreFileName()),
			tr("Could not open '%1' for writing.").arg(QDir::toNativeSeparators(file.fileName())));
		return;
	}
	const QByteArray updated = _repo->ignoreFileWithPatternAdded(file.readAll(), pattern);
	file.seek(0);
	file.write(updated);
	file.resize(updated.size());
	file.close();
	_repo->refresh();
}

void CommitSession::showError(const QString& title, const QString& details)
{
	// The command's output verbatim: hook output is what makes a rejected commit diagnosable
	_prompts.notice(title, title + QLatin1Char('.'), details);
}

bool CommitSession::blockedByMutationInFlight()
{
	if (!_repo->mutationInFlight())
		return false;

	_prompts.notice(tr("Repository is busy"),
		tr("Another operation is changing the repository, so nothing was done.\nRetry once it has finished."));
	return true;
}

bool CommitSession::blockedByWriteInFlight()
{
	if (blockedByMutationInFlight())
		return true;
	if (!_repo->pushInFlight())
		return false;

	_prompts.notice(tr("Repository is busy"), tr("A push is running, so nothing was done.\nRetry once it has finished."));
	return true;
}

void CommitSession::commit(bool pushAfterwards)
{
	if (_repo->mutationInFlight())
		return;

	// doCommit re-checks this stamp: the reattach and confirm dialogs below outlive the state decided against
	const StateStamp stamp = _repo->stateStamp();

	// A merge commit takes every tracked change, so an unresolved row would go in with its conflict markers
	const QStringList unresolved = _files.unresolvedConflictPaths();
	if (!unresolved.isEmpty())
	{
		_prompts.notice(tr("Unresolved conflicts"),
			tr("%1 file(s) still have conflicts. Edit each one, then mark it resolved. %2\n\n%3")
				.arg(QString::number(unresolved.size()), _hints.markResolved, listedPaths(unresolved)));
		return;
	}

	_repo->beginMutation(this);
	if (!_repo->state().detached)
	{
		confirmUntrackedThenCommit(pushAfterwards, stamp);
		return;
	}
	reattachHeadForCommit([this, pushAfterwards, stamp](bool reattached) {
		if (reattached)
			confirmUntrackedThenCommit(pushAfterwards, stamp);
		else
			_repo->endMutation();
	});
}

void CommitSession::confirmUntrackedThenCommit(bool pushAfterwards, StateStamp decisionStamp)
{
	const QStringList untracked = _files.checkedUntrackedPaths();
	if (!untracked.isEmpty())
	{
		const auto answer = _prompts.ask(tr("Start tracking new files?"),
			tr("%1 checked file(s) are not tracked yet. Committing will add them to the repository:\n\n%2")
				.arg(untracked.size()).arg(listedPaths(untracked)),
			{ tr("Track and commit") });
		if (answer != 0)
		{
			_repo->endMutation();
			return;
		}
	}
	doCommit(pushAfterwards, decisionStamp);
}

// Takes only a candidate whose ref already points at HEAD: moving a branch is left to reattachHead()
void CommitSession::reattachHeadForCommit(std::function<void(bool reattached)> onDone)
{
	std::vector<ReattachCandidate> candidates = _repo->state().reattachCandidates;
	std::erase_if(candidates, [](const ReattachCandidate& candidate) { return !candidate.tipIsHead(); });
	if (candidates.empty())
	{
		assert_unconditional_r("Committing is disabled on a detached HEAD without such a candidate");
		onDone(false);
		return;
	}

	const std::optional<ReattachCandidate> chosen = chooseReattachCandidate(std::move(candidates), _repo->stateStamp());
	if (!chosen)
	{
		onDone(false);
		return;
	}
	_repo->reattachHead(*chosen, [this, onDone](std::expected<void, QString> result) {
		if (!result)
			showError(tr("Could not put HEAD on a branch"), result.error());
		onDone(result.has_value());
	});
}

void CommitSession::reattachHead()
{
	if (_repo->writeInFlight())
		return;

	const std::optional<ReattachCandidate> chosen = chooseReattachCandidate(_repo->state().reattachCandidates, _repo->stateStamp());
	if (!chosen || blockedByWriteInFlight())
		return;

	_repo->beginMutation(this);
	_repo->reattachHead(*chosen, mutationDone(tr("Could not put HEAD on a branch")));
}

std::optional<ReattachCandidate> CommitSession::chooseReattachCandidate(std::vector<ReattachCandidate> candidates, const StateStamp& stamp)
{
	assert_and_return_r(!candidates.empty(), {});
	if (candidates.size() == 1)
		return candidates.front();

	QStringList descriptions, actions;
	for (const ReattachCandidate& candidate : candidates)
	{
		descriptions.push_back(reattachDescription(candidate));
		actions.push_back(reattachActionText(candidate));
	}
	const std::optional<int> answer = _prompts.ask(tr("Not on a branch"),
		tr("Which branch should HEAD be put on?\n\n%1").arg(descriptions.join(QLatin1Char('\n'))), actions);
	if (!answer || stateMovedSince(_prompts, *_repo, stamp))
		return {};
	return candidates[size_t(*answer)];
}

void CommitSession::doCommit(bool pushAfterwards, StateStamp decisionStamp)
{
	// The last check before the write: the whole chain from commit() - dialogs and the asynchronous
	// reattach - acted on the stamped state, and the commit mode below is chosen from it
	if (stateMovedSince(_prompts, *_repo, decisionStamp))
	{
		_repo->endMutation();
		return;
	}

	const QString message = _message.message();
	const QStringList pathspec = _files.checkedPathspec();
	const QStringList untracked = _files.checkedUntrackedPaths();
	assert_r(!message.trimmed().isEmpty() && !pathspec.isEmpty());
	assert_r(_repo->mutationInFlight()); // held by commit() across the reattach and the dialogs

	const auto onDone = [this, message, pushAfterwards](std::expected<void, QString> result) {
		_repo->endMutation();
		if (!result)
		{
			showError(tr("Commit failed"), result.error());
			_repo->refresh();
			return;
		}
		if (_message.message() == message) // text typed while the commit ran stays put
			_message.setMessage({});
		_repo->refresh();
		if (pushAfterwards)
			_push.start(PushMode::Branch);
	};

	if (_repo->state().mergeCommitRequired())
		_repo->commitMergeState(message, untracked, onDone);
	else
		_repo->commit(message, pathspec, untracked, onDone);
}

void CommitSession::deleteToTrash(const std::vector<FileEntry>& selection)
{
	// Submodules and already-deleted rows are skipped
	QStringList untrackedPaths, addedPaths, trackedPaths;
	QSet<QString> repositoryPaths; // the only rows that are folders
	for (const FileEntry& entry : selection)
	{
		if (entry.isSubmodule || entry.type == ChangeType::Deleted)
			continue;
		if (entry.isUntrackedRepository)
			repositoryPaths.insert(entry.path);
		if (entry.type == ChangeType::Untracked)
			untrackedPaths.push_back(entry.path);
		else if (entry.type == ChangeType::Added)
			addedPaths.push_back(entry.path);
		else
			trackedPaths.push_back(entry.path);
	}
	if (untrackedPaths.isEmpty() && addedPaths.isEmpty() && trackedPaths.isEmpty())
		return;

	// A single untracked file goes to the trash unprompted, as it would from a file manager.
	// Anything more asks first, and the dialog names the untracked files too: they are deleted with the rest.
	// A repository always asks: it may hold unpushed commits
	if (!trackedPaths.isEmpty() || !addedPaths.isEmpty() || untrackedPaths.size() > 1 || !repositoryPaths.isEmpty())
	{
		QStringList prompted = trackedPaths + addedPaths + untrackedPaths;
		for (QString& path : prompted)
		{
			if (repositoryPaths.contains(path))
				path += QLatin1Char('/');
		}
		const qsizetype repositoryCount = repositoryPaths.size();
		const qsizetype fileCount = prompted.size() - repositoryCount;
		const QString files = fileCount == 1 ? tr("1 file") : tr("%1 files").arg(fileCount);
		const QString repositories = repositoryCount == 1 ? tr("1 repository") : tr("%1 repositories").arg(repositoryCount);
		const QString title = repositoryCount == 0 ? tr("Delete files?")
			: fileCount == 0 ? (repositoryCount == 1 ? tr("Delete repository?") : tr("Delete repositories?"))
			: tr("Delete files and repositories?");
		const QString counted = repositoryCount == 0 ? files : fileCount == 0 ? repositories : tr("%1 and %2").arg(files, repositories);
		const auto answer = _prompts.ask(title,
			tr("Move %1 to the %2?\n\n%3").arg(counted, trashName(), listedPaths(prompted)), { tr("Delete") });
		if (answer != 0)
			return;
	}
	// Trashing takes no lock, and must not run during another flow's mutation
	if (blockedByMutationInFlight())
		return;

	const auto trashAllThenRefresh = [this](const QStringList& paths) {
		for (const QString& path : paths)
		{
			if (_moveToTrash(QDir(_repo->path()).filePath(path)))
				continue;
			// Never fall back to a permanent delete
			_prompts.notice(tr("Delete failed"),
				tr("Could not move '%1' to the %2 (it may be locked, or the volume has no %2).\n"
				   "The remaining items were not deleted.").arg(path, trashName()), {});
			break;
		}
		_repo->refresh();
	};

	if (!addedPaths.isEmpty())
	{
		// Un-add first, or the index would point at a file that no longer exists
		_repo->beginMutation(this);
		_repo->unAdd(addedPaths, [this, paths = untrackedPaths + trackedPaths + addedPaths, trashAllThenRefresh](std::expected<void, QString> result) {
			_repo->endMutation();
			if (!result)
			{
				showError(tr("Failed to un-add before deleting"), result.error());
				return;
			}
			trashAllThenRefresh(paths);
		});
		return;
	}

	trashAllThenRefresh(untrackedPaths + trackedPaths);
}

void CommitSession::discard(const std::vector<FileEntry>& selection)
{
	// Restoring a path to HEAD mid-operation would silently drop the operation's result for it.
	// Read here, not left to the view that offered the action: a refresh since then can have found one.
	if (_repo->state().operationInProgress())
		return;

	// A lone submodule row discards what is uncommitted inside it. No row is ever both: a submodule whose
	// content blocks its pointer is not discardable() at all.
	if (selection.size() == 1 && selection.front().contentDiscardable())
	{
		discardSubmoduleContent(selection.front());
		return;
	}

	// Added rows are un-added rather than restored: discardChanges() would delete the file, and no flow here
	// destroys content that was never committed.
	QStringList pathspec, promptPaths, addedPaths;
	bool anySubmodule = false;
	int skippedRows = 0;
	for (const FileEntry& entry : selection)
	{
		if (!entry.discardable())
		{
			++skippedRows; // a deliberate no-op in a mixed selection
			continue;
		}
		if (!entry.isSubmodule && entry.type == ChangeType::Added)
		{
			addedPaths.push_back(entry.path);
			continue;
		}
		promptPaths.push_back(entry.path);
		pathspec.push_back(entry.path);
		if (!entry.oldPath.isEmpty())
			pathspec.push_back(entry.oldPath); // both sides, or the old name of a rename stays deleted
		anySubmodule |= entry.isSubmodule;
	}
	if (pathspec.isEmpty() && addedPaths.isEmpty())
		return;

	if (!promptPaths.isEmpty()) // un-adding alone loses nothing, so it needs no confirmation
	{
		QString text = tr("Discard all changes to %1 file(s)? This cannot be undone.\n\n%2")
			.arg(promptPaths.size()).arg(listedPaths(promptPaths));
		if (anySubmodule)
			text += tr("\n\nDiscarding a submodule's pointer change checks out the recorded commit inside it, leaving the submodule on a detached HEAD.");
		if (!addedPaths.isEmpty())
			text += tr("\n\n%1 added file(s) will be un-added and left on disk.").arg(addedPaths.size());
		if (skippedRows > 0)
			text += tr("\n\n%1 other selected row(s) will be left as they are: untracked files, and submodules with "
					   "modified or unreadable content, cannot be discarded.").arg(skippedRows);

		const StateStamp stamp = _repo->stateStamp();
		const auto answer = _prompts.ask(tr("Discard changes?"), text, { tr("Discard") });
		if (answer != 0 || stateMovedSince(_prompts, *_repo, stamp))
			return;
	}
	if (blockedByMutationInFlight())
		return;

	const auto unAddThenRefresh = [this, addedPaths] {
		if (addedPaths.isEmpty())
		{
			_repo->endMutation();
			_repo->refresh();
			return;
		}
		_repo->unAdd(addedPaths, mutationDone(tr("Un-add failed")));
	};

	_repo->beginMutation(this);
	if (pathspec.isEmpty())
	{
		unAddThenRefresh();
		return;
	}

	_repo->discardChanges(pathspec, [this, unAddThenRefresh](std::expected<void, QString> result) {
		if (!result)
		{
			_repo->endMutation();
			showError(tr("Discard failed"), result.error());
			_repo->refresh();
			return;
		}
		unAddThenRefresh();
	});
}

void CommitSession::discardSubmoduleContent(const FileEntry& submodule)
{
	const QString path = submodule.path;
	// The stamp spans the plan queries and the dialog: the state the plan describes must still stand at the write
	const StateStamp stamp = _repo->stateStamp();
	_discardPlanInFlight = true;
	_repo->submoduleDiscardPlan(path, this, [this, path, stamp](SubmoduleDiscardPlan plan) {
		_discardPlanInFlight = false;
		if (!plan.refusal.isEmpty())
		{
			showError(tr("Cannot discard the changes inside '%1'").arg(path), plan.refusal);
			return;
		}

		if (!plan.restored.isEmpty()) // taking files out of tracking alone loses nothing, as in discard()
		{
			QString text = tr("Discard all changes inside '%1'? This cannot be undone.\n\n%2")
				.arg(path, listedPaths(plan.restored));
			if (!plan.keptOnDisk.isEmpty())
				text += tr("\n\n%1 file(s) its last commit does not have will be taken out of version control and left on disk.")
					.arg(plan.keptOnDisk.size());
			text += tr("\n\nUntracked files are left alone, and the submodule stays on its branch.");

			if (_prompts.ask(tr("Discard changes?"), text, { tr("Discard") }) != 0)
				return;
		}
		if (stateMovedSince(_prompts, *_repo, stamp) || blockedByMutationInFlight())
			return;

		startSubmoduleContentDiscard(path, plan);
	});
}

void CommitSession::startSubmoduleContentDiscard(const QString& path, const SubmoduleDiscardPlan& plan)
{
	_repo->beginMutation(this);
	_repo->discardSubmoduleContent(path, plan, mutationDone(tr("Discard failed")));
}

void CommitSession::undoLastCommit()
{
	// A push in flight blocks this too: the refusal is computed from pre-push state, and undoing the
	// commit a running push is publishing is the rewrite AlreadyPushed exists to prevent
	if (_repo->writeInFlight())
		return;

	// Decided on a fresh state: a commit or push made outside the app since the last refresh changes the
	// refusal and the message restored
	_repo->beginMutation(this);
	_repo->refresh([this] { confirmThenUndoLastCommit(); });
}

void CommitSession::confirmThenUndoLastCommit()
{
	assert_r(_repo->mutationInFlight());

	const RepoState& state = _repo->state();
	if (!state.known())
	{
		_repo->endMutation(); // the refresh could not read the state; the read failure strip says why
		return;
	}

	const UndoRefusal refusal = state.lastCommitUndoRefusal();
	if (refusal != UndoRefusal::None)
	{
		_repo->endMutation();
		const auto reason = [&state, refusal] {
			switch (refusal)
			{
			case UndoRefusal::Unborn: return tr("There is nothing to undo: this repository has no commits yet.");
			case UndoRefusal::Detached:
				return tr("HEAD is detached, so there is no upstream to check whether the last commit has been pushed.");
			case UndoRefusal::OperationInProgress:
				return tr("A merge, rebase, cherry-pick, revert or bisect is in progress. Finish or abort it first.");
			case UndoRefusal::MergeCommit: return tr("The last commit is a merge, and undoing it would leave the merge half done.");
			case UndoRefusal::RootCommit:
				return tr("The last commit is the only one in this repository, so there is no earlier commit to go back to.");
			case UndoRefusal::AlreadyPushed:
				return tr("The last commit has already been pushed to %1. Undoing it would rewrite published history.").arg(state.upstream);
			case UndoRefusal::UpstreamGone:
				return tr("The upstream branch %1 is gone - deleted on the remote - so whether the last commit "
					"was pushed cannot be checked.").arg(state.upstream);
			case UndoRefusal::None: break;
			}
			return QString{};
		}();
		_prompts.notice(tr("Cannot undo the last commit"), reason, {}, UserPrompts::NoticeKind::Information);
		return;
	}

	const StateStamp stamp = _repo->stateStamp();
	const auto answer = _prompts.ask(tr("Undo the last commit?"),
		tr("'%1' will be undone. Its changes return to this list as uncommitted changes; the working tree "
			"is not modified.").arg(subjectOrPlaceholder(state.headSubject())),
		{ tr("Undo commit") });
	if (answer != 0 || stateMovedSince(_prompts, *_repo, stamp))
	{
		_repo->endMutation();
		return;
	}

	_repo->undoLastCommit([this, message = state.headMessage, done = mutationDone(tr("Undo failed"))](std::expected<void, QString> result) {
		if (result && _message.message().trimmed().isEmpty())
			_message.setMessage(message);
		done(std::move(result));
	});
}

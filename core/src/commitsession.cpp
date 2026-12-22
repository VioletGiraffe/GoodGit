#include "commitsession.h"
#include "userprompts.h"
#include "writeflow.h"

#include "assert/advanced_assert.h"

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QFile>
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

} // namespace

CommitSession::CommitSession(std::shared_ptr<Repository> repo, FrontEnd frontEnd) :
	_repo{ std::move(repo) },
	_prompts{ frontEnd.prompts },
	_message{ frontEnd.message },
	_hints{ std::move(frontEnd.hints) },
	_push{ _repo, frontEnd.prompts, frontEnd.pushLog }
{
}

CommitHeader CommitSession::header(const IncomingCheck& incomingCheck) const
{
	return commitHeader(_repo->name(), _repo->state(), incomingCheck);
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
	if (answer != 0 || stateMovedSince(_prompts, *_repo, stamp))
		return;

	_repo->beginMutation(this);
	_repo->abortOperation(mutationDone(tr("Abort failed")));
}

void CommitSession::addToIndex(const std::vector<FileEntry>& selection)
{
	const QStringList paths = pathsWhere(selection,
		[](const FileEntry& entry) { return !entry.isSubmodule && entry.type == ChangeType::Untracked && !entry.isUntrackedRepository; });
	if (paths.isEmpty())
		return;
	_repo->beginMutation(this);
	_repo->addToIndex(paths, mutationDone(tr("Add failed")));
}

void CommitSession::markResolved(const std::vector<FileEntry>& selection)
{
	const QStringList paths = pathsWhere(selection,
		[](const FileEntry& entry) { return entry.type == ChangeType::Conflicted; });
	if (paths.isEmpty())
		return;
	_repo->beginMutation(this);
	_repo->markResolved(paths, mutationDone(tr("Failed to mark resolved")));
}

void CommitSession::unAdd(const std::vector<FileEntry>& selection)
{
	const QStringList paths = pathsWhere(selection,
		[](const FileEntry& entry) { return !entry.isSubmodule && entry.type == ChangeType::Added; });
	if (paths.isEmpty())
		return;
	_repo->beginMutation(this);
	_repo->unAdd(paths, mutationDone(tr("Un-add failed")));
}

void CommitSession::addPatternToIgnoreFile(const IgnorePattern& pattern)
{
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

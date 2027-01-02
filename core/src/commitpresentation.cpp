#include "commitpresentation.h"
#include "changedfiles.h"

DISABLE_COMPILER_WARNINGS
#include <QObject>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <iterator>
#include <vector>

namespace {

constexpr size_t MaxListedReattachObstacles = 3; // the strip is one paragraph

// The op strip opens with the operation's name, which a backend holds in its command's spelling
QString capitalized(const QString& text)
{
	return text.isEmpty() ? text : QString{ text.front().toUpper() } + text.sliced(1);
}

} // namespace

bool incomingCheckPossible(const RepoState& state)
{
	return !state.incomingSource().isEmpty() && !state.upstreamGone;
}

QString reattachDescription(const ReattachCandidate& candidate)
{
	const QString refOnly = QString::number(candidate.refOnlyCommits);
	const QString headOnly = QString::number(candidate.headOnlyCommits);
	switch (candidate.kind)
	{
	case ReattachCandidate::Kind::AtHead:
		return QObject::tr("'%1' points here.").arg(candidate.branch);
	case ReattachCandidate::Kind::Move:
		if (candidate.upstreamLacksHead && candidate.refOnlyCommits == 0)
			return QObject::tr("'%1' is %2 commit(s) behind here, and %3 lacks this commit.").arg(candidate.branch, headOnly, candidate.upstream);
		if (candidate.upstreamLacksHead)
			return QObject::tr("'%1' has %2 commit(s) this one lacks and lacks %3 of its; %4 has the branch's commits, not this one.")
				.arg(candidate.branch, refOnly, headOnly, candidate.upstream);
		if (candidate.refOnlyCommits == 0)
			return QObject::tr("'%1' is %2 commit(s) behind here, and %3 contains this commit.").arg(candidate.branch, headOnly, candidate.upstream);
		if (candidate.headOnlyCommits == 0)
			return QObject::tr("'%1' is %2 commit(s) ahead of here, and %3 has all of them.").arg(candidate.branch, refOnly, candidate.upstream);
		return QObject::tr("'%1' has %2 commit(s) this one lacks and lacks %3 of its; %4 contains both.")
			.arg(candidate.branch, refOnly, headOnly, candidate.upstream);
	case ReattachCandidate::Kind::Create:
		if (candidate.upstreamLacksHead && candidate.refOnlyCommits == 0)
			return QObject::tr("This commit is %1 commit(s) past %2, and there is no local '%3' yet.").arg(headOnly, candidate.upstream, candidate.branch);
		if (candidate.upstreamLacksHead)
			return QObject::tr("This commit forked from %1, which has %2 commit(s) this one lacks, and there is no local '%3' yet.")
				.arg(candidate.upstream, refOnly, candidate.branch);
		if (candidate.refOnlyCommits == 0)
			return QObject::tr("%1 points here, and there is no local '%2' yet.").arg(candidate.upstream, candidate.branch);
		return QObject::tr("%1 contains this commit, %2 commit(s) further on, and there is no local '%3' yet.")
			.arg(candidate.upstream, refOnly, candidate.branch);
	}
	return {};
}

namespace {

// Why no branch is a candidate, as sentences
QString reattachObstaclesText(const std::vector<ReattachObstacle>& obstacles)
{
	if (obstacles.empty())
		return QObject::tr("No local branch points here, and no remote branch contains this commit.");

	QStringList sentences;
	for (size_t i = 0; i < std::min(obstacles.size(), MaxListedReattachObstacles); ++i)
	{
		const ReattachObstacle& obstacle = obstacles[i];
		switch (obstacle.reason)
		{
		case ReattachObstacle::Reason::Unpushed:
			sentences.push_back(QObject::tr("'%1' has %2 commit(s) that %3 lacks.")
				.arg(obstacle.branch, QString::number(obstacle.unpushedCommits), obstacle.upstream));
			break;
		case ReattachObstacle::Reason::CheckedOutElsewhere:
			sentences.push_back(QObject::tr("'%1' is checked out in another worktree.").arg(obstacle.branch));
			break;
		case ReattachObstacle::Reason::NameTaken:
			sentences.push_back((obstacle.upstreamLacksHead ? QObject::tr("This commit forked from %1, but the local '%2' does not track it.")
				: QObject::tr("%1 contains this commit, but the local '%2' does not track it.")).arg(obstacle.upstream, obstacle.branch));
			break;
		}
	}
	if (obstacles.size() > MaxListedReattachObstacles)
		sentences.push_back(QObject::tr("%1 more branch(es) are ruled out as well.").arg(obstacles.size() - MaxListedReattachObstacles));
	return sentences.join(QLatin1Char(' '));
}

// Not during a bisect or a rebase, which detach HEAD as a matter of course: the operation strip explains, and HEAD must stay where it is
[[nodiscard]] bool detachedHeadNeedsBranch(const RepoState& state)
{
	return state.detached && !state.opBlocksCommit();
}

} // namespace

QString reattachActionText(const ReattachCandidate& candidate)
{
	switch (candidate.kind)
	{
	case ReattachCandidate::Kind::AtHead:
		return QObject::tr("Check out '%1'").arg(candidate.branch);
	case ReattachCandidate::Kind::Move:
		return candidate.refOnlyCommits == 0 ? QObject::tr("Fast-forward '%1' here").arg(candidate.branch)
			: QObject::tr("Move '%1' here").arg(candidate.branch);
	case ReattachCandidate::Kind::Create:
		return QObject::tr("Create '%1' tracking %2").arg(candidate.branch, candidate.upstream);
	}
	return {};
}

QString subjectOrPlaceholder(const QString& subject)
{
	return subject.isEmpty() ? QObject::tr("<no commit title>") : subject;
}

CommitHeader commitHeader(const QString& repositoryName, const RepoState& state, const IncomingCheck& incomingCheck)
{
	CommitHeader header;
	const QString shortHeadSha = shortSha(state.headSha);

	header.repositoryName = repositoryName;
	header.branch = state.detached ? QObject::tr("detached HEAD at %1").arg(shortHeadSha)
		: state.unborn ? state.branch + QObject::tr(" (no commits yet)")
		: state.branch;

	if (state.upstream.isEmpty())
		header.upstream = state.unborn || state.detached ? QString{} : QObject::tr("no upstream");
	else if (state.upstreamGone)
		header.upstream = QObject::tr("upstream %1 is gone").arg(state.upstream);
	// Only somewhere to push to: no check ever runs, and the count to push needs none
	else if (!incomingCheckPossible(state))
	{
		header.upstream = state.ahead > 0 ? QObject::tr("%1 to push to %2").arg(state.ahead).arg(state.upstream)
			: QObject::tr("nothing to push to %1").arg(state.upstream);
	}
	// No count is shown before a check has succeeded: the counts are only as current as the last one
	else if (incomingCheck.outcome == IncomingCheck::Outcome::None)
		header.upstream = QObject::tr("checking %1...").arg(state.incomingSource());
	else if (incomingCheck.outcome == IncomingCheck::Outcome::Failed)
		header.upstream = QObject::tr("could not check %1").arg(state.incomingSource());
	else if (state.ahead > 0 && state.behind > 0)
	{
		header.upstream = state.incomingSource() == state.upstream
			? QObject::tr("%1 to push, %2 behind %3").arg(state.ahead).arg(state.behind).arg(state.upstream)
			: QObject::tr("%1 to push to %2, %3 behind %4").arg(state.ahead).arg(state.upstream).arg(state.behind).arg(state.incomingSource());
	}
	else if (state.ahead > 0)
		header.upstream = QObject::tr("%1 to push to %2").arg(state.ahead).arg(state.upstream);
	else if (state.behind > 0)
		header.upstream = QObject::tr("%1 behind %2").arg(state.behind).arg(state.incomingSource());
	else
		header.upstream = QObject::tr("in sync with %1").arg(state.incomingSource());

	header.pushLabel = state.ahead > 0 ? QObject::tr("Push (%1)").arg(state.ahead) : QObject::tr("Push");

	if (!state.unpushedSubjects.isEmpty())
	{
		QStringList lines = state.unpushedSubjects;
		if (state.ahead > lines.size())
			lines.push_back(QObject::tr("... and %1 more").arg(state.ahead - lines.size()));
		header.unpushedSubjects = lines.join(QLatin1Char('\n'));
	}
	header.upstreamDetail = state.upstreamGone
		? QObject::tr("The upstream branch no longer exists on the remote - deleted or pruned. Pushing recreates it.")
		: incomingCheckPossible(state) && incomingCheck.outcome == IncomingCheck::Outcome::Failed ? incomingCheck.error
		: header.unpushedSubjects;

	if (!state.unborn)
	{
		const QString parentSubject = subjectOrPlaceholder(state.headSubject());
		header.parent = QObject::tr("Parent: %1").arg(parentSubject);
		header.parentDetail = QStringLiteral("%1 %2").arg(shortHeadSha, parentSubject);
	}

	header.title = QStringLiteral("%1 [%2] - GoodGit").arg(repositoryName, state.detached ? QStringLiteral("detached") : state.branch);
	return header;
}

CommitStrips commitStrips(const RepoState& state, qsizetype unresolvedConflicts, const CommitHints& hints)
{
	CommitStrips strips;

	if (!state.known())
		strips.readFailure = QObject::tr("Could not read this repository: %1\nThe list below is from the last successful refresh. "
			"Committing, discarding and deleting are disabled until a refresh succeeds. %2").arg(state.readFailure, hints.refresh);

	// The operation is named as its own system names it: an hg graft is not a cherry-pick to whoever started it
	if (state.op == RepoOp::Bisect)
		strips.operation = QObject::tr("Bisect in progress: committing is disabled until it ends, since a new commit would fall "
					"outside the search range.");
	else if (state.opBlocksCommit())
		strips.operation = QObject::tr("%1 in progress: committing is disabled, since it is finished by continuing it (%2). %3")
			.arg(capitalized(state.opHint.name), state.opHint.continueCommand, hints.continueOperation);
	else if (state.op != RepoOp::None)
		strips.operation = QObject::tr("%1 in progress: all changes must be committed together.").arg(capitalized(state.opHint.name));
	// A row reads Conflicted only while an operation is in progress, so this always extends the line above
	if (unresolvedConflicts > 0)
		strips.operation += QObject::tr(" %1 file(s) are still conflicted and must be marked resolved first.").arg(unresolvedConflicts);

	// Not blocking: another head is ordinary in Mercurial
	if (state.commitAddsHead && !state.opBlocksCommit())
		strips.newHead = QObject::tr("Not at a head of '%1': committing here adds another head to it. A push refuses a second head on the remote "
			 "until the two are merged.").arg(state.branch);

	if (!detachedHeadNeedsBranch(state))
		return strips;

	const std::vector<ReattachCandidate>& candidates = state.reattachCandidates;
	if (candidates.empty())
	{
		strips.detached = QObject::tr("Not on a branch, and no branch can take this commit without moving the working tree or "
			"dropping commits. %1 Committing is blocked - check out a branch first.").arg(reattachObstaclesText(state.reattachObstacles));
		return strips;
	}

	const QString offer = candidates.size() == 1 ? reattachDescription(candidates.front())
		: QObject::tr("%1 branches can take this commit without moving the working tree.").arg(candidates.size());
	strips.reattachAction = candidates.size() == 1 ? reattachActionText(candidates.front()) : QObject::tr("Choose a branch...");

	// What a commit on a detached HEAD chooses from
	std::vector<ReattachCandidate> takenAtCommit;
	std::ranges::copy_if(candidates, std::back_inserter(takenAtCommit), &ReattachCandidate::tipIsHead);
	QString onCommit;
	if (takenAtCommit.empty())
		onCommit = QObject::tr("Committing is blocked until HEAD is on a branch.");
	else if (takenAtCommit.size() > 1)
		onCommit = QObject::tr("Committing asks which branch to put HEAD on.");
	else if (takenAtCommit.front().kind == ReattachCandidate::Kind::AtHead)
		onCommit = QObject::tr("Committing checks out '%1' first.").arg(takenAtCommit.front().branch);
	else
		onCommit = QObject::tr("Committing creates '%1' tracking %2 first.").arg(takenAtCommit.front().branch, takenAtCommit.front().upstream);

	strips.detached = QObject::tr("Not on a branch. %1 %2").arg(offer, onCommit);
	return strips;
}

CommitControls commitControls(const RepoState& state, const ChangedFiles& files, bool messageIsBlank, WriteLocks locks)
{
	CommitControls controls;
	controls.checkedCount = files.checkedCount();
	controls.checkableCount = files.checkableCount();
	controls.checkedSummary = QObject::tr("%1 of %2 checked").arg(controls.checkedCount).arg(controls.checkableCount);
	controls.checkedLineTotals = files.checkedLineTotals();

	const bool canActOnList = !locks.mutation && state.known();
	const bool writeInFlight = locks.mutation || locks.push;

	const bool detachedAndStuck = state.detached && std::ranges::none_of(state.reattachCandidates, &ReattachCandidate::tipIsHead);
	controls.canCommit = controls.checkedCount > 0 && !messageIsBlank && !detachedAndStuck && !state.opBlocksCommit() && canActOnList;
	controls.canCommitAndPush = controls.canCommit && !locks.push;
	controls.commitLabel = state.mergeCommitRequired() ? QObject::tr("Commit (%1 files)").arg(controls.checkedCount)
		: QObject::tr("Commit %1 file(s)").arg(controls.checkedCount);

	controls.canPush = !writeInFlight;
	controls.canCheckIncoming = incomingCheckPossible(state);
	controls.canPushOneByOne = !writeInFlight && !state.upstream.isEmpty() && !state.upstreamGone && state.ahead > 0;
	// The history-changing actions wait for a push too: it is publishing the history they would rewrite
	const bool canChangeHistory = canActOnList && !locks.push;
	// Undoing the last commit reports every refusal itself, so nothing else disables it
	controls.canUndoLastCommit = canChangeHistory;
	controls.canReattach = detachedHeadNeedsBranch(state) && !state.reattachCandidates.empty() && canChangeHistory;
	controls.canAbortOperation = state.operationInProgress() && canChangeHistory;
	// A continue command is named exactly where the backend can run it, and every such command refuses
	// while a conflict is still unresolved
	controls.canContinueOperation = !state.opHint.continueCommand.isEmpty() && files.unresolvedConflictPaths().isEmpty() && canChangeHistory;
	return controls;
}

RowActions rowActionsFor(const std::vector<FileEntry>& selection)
{
	RowActions actions;
	for (const FileEntry& entry : selection)
	{
		actions.discard |= entry.discardable();
		// The rest is for files. A submodule's history is its own repository's: nestedRepositoryHistory.
		if (entry.isSubmodule)
			continue;
		actions.add |= entry.type == ChangeType::Untracked && !entry.isUntrackedRepository;
		actions.unAdd |= entry.type == ChangeType::Added;
		actions.markResolved |= entry.type == ChangeType::Conflicted;
		actions.deleteToTrash |= entry.type != ChangeType::Deleted;
		// An untracked or newly added file is in no commit
		if (entry.type != ChangeType::Untracked && entry.type != ChangeType::Added)
			actions.fileHistoryPaths << (entry.oldPath.isEmpty() ? entry.path : entry.oldPath); // nothing is committed at a rename's new path yet
	}
	if (selection.size() != 1)
		return actions;

	const FileEntry& row = selection.front();
	// A lone submodule row discards what is uncommitted inside it. One row only: the confirmation lists the
	// paths inside that one submodule.
	actions.discard |= row.contentDiscardable();
	actions.nestedRepositoryHistory = row.isSubmodule || row.isUntrackedRepository;
	if (row.isSubmodule)
		return actions;

	actions.addToIgnoreFile = row.type == ChangeType::Untracked;
	const bool existsOnDisk = row.type != ChangeType::Deleted;
	actions.open = existsOnDisk;
	actions.showInFileManager = existsOnDisk;
	actions.edit = existsOnDisk && !row.isUntrackedRepository; // a directory is not text
	return actions;
}

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "changedfiles.h"
#include "commitpresentation.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <utility>
#include <vector>

namespace {

const QString HeadSha = QStringLiteral("0123456789abcdef0123456789abcdef01234567");

// On main at a commit, tracking origin/main
[[nodiscard]] RepoState trackingState()
{
	RepoState state;
	state.branch = QStringLiteral("main");
	state.headSha = HeadSha;
	state.headMessage = QStringLiteral("Subject\n\nBody");
	state.headParentCount = 1;
	state.upstream = QStringLiteral("origin/main");
	return state;
}

[[nodiscard]] RepoState detachedState(std::vector<ReattachCandidate> candidates)
{
	RepoState state;
	state.headSha = HeadSha;
	state.headMessage = QStringLiteral("Subject");
	state.detached = true;
	state.reattachCandidates = std::move(candidates);
	return state;
}

[[nodiscard]] RepoState stateInOperation(RepoOp op, const QString& name, const QString& continueCommand = {})
{
	RepoState state = trackingState();
	state.op = op;
	state.opHint = { .name = name, .continueCommand = continueCommand };
	return state;
}

const IncomingCheck CheckSucceeded{ IncomingCheck::Outcome::Succeeded, {} };
const CommitHints Hints{ .refresh = QStringLiteral("REFRESH HINT."), .continueOperation = QStringLiteral("CONTINUE HINT.") };

// One modified file and one untracked file, checked as given
void setTwoRows(ChangedFiles& files, bool modifiedChecked, bool untrackedChecked, bool mergeMode = false)
{
	files.setEntries({ FileEntry{ .path = QStringLiteral("a.txt"), .type = ChangeType::Modified },
		FileEntry{ .path = QStringLiteral("new.txt"), .type = ChangeType::Untracked } }, mergeMode);
	files.setRowChecked(0, modifiedChecked);
	files.setRowChecked(1, untrackedChecked);
}

} // namespace

TEST_CASE("The header shows no counts before an incoming check has succeeded", "[presentation]")
{
	RepoState state = trackingState();
	state.ahead = 2;
	state.behind = 1;

	CHECK(commitHeader(QStringLiteral("repo"), state, {}).upstream == QStringLiteral("checking origin/main..."));

	const CommitHeader failed = commitHeader(QStringLiteral("repo"), state, { IncomingCheck::Outcome::Failed, QStringLiteral("no route") });
	CHECK(failed.upstream == QStringLiteral("could not check origin/main"));
	CHECK(failed.upstreamDetail == QStringLiteral("no route"));

	CHECK(commitHeader(QStringLiteral("repo"), state, CheckSucceeded).upstream == QStringLiteral("2 to push, 1 behind origin/main"));
}

TEST_CASE("The header names the path a push contacts and the one an incoming check contacts where they differ", "[presentation]")
{
	RepoState state = trackingState();
	state.upstream = QStringLiteral("default-push");
	state.separateIncomingSource = QStringLiteral("default");
	const auto upstreamText = [&](const IncomingCheck& check) { return commitHeader(QStringLiteral("repo"), state, check).upstream; };

	CHECK(upstreamText({}) == QStringLiteral("checking default..."));
	CHECK(upstreamText({ IncomingCheck::Outcome::Failed, QStringLiteral("no route") }) == QStringLiteral("could not check default"));
	CHECK(upstreamText(CheckSucceeded) == QStringLiteral("in sync with default"));
	state.behind = 1;
	CHECK(upstreamText(CheckSucceeded) == QStringLiteral("1 behind default"));
	state.ahead = 2;
	CHECK(upstreamText(CheckSucceeded) == QStringLiteral("2 to push to default-push, 1 behind default"));
	state.behind = 0;
	CHECK(upstreamText(CheckSucceeded) == QStringLiteral("2 to push to default-push"));

	state.separateIncomingSource = QString{}; // nowhere to pull from
	CHECK_FALSE(incomingCheckPossible(state));
	CHECK(upstreamText({}) == QStringLiteral("2 to push to default-push"));
	state.ahead = 0;
	CHECK(upstreamText({}) == QStringLiteral("nothing to push to default-push"));
	// A check that failed before the path to pull from was removed
	const CommitHeader afterFailure = commitHeader(QStringLiteral("repo"), state, { IncomingCheck::Outcome::Failed, QStringLiteral("no route") });
	CHECK(afterFailure.upstream == QStringLiteral("nothing to push to default-push"));
	CHECK(afterFailure.upstreamDetail.isEmpty());
}

TEST_CASE("The header says where the branch stands against its upstream", "[presentation]")
{
	const auto upstreamText = [](const RepoState& state) { return commitHeader(QStringLiteral("repo"), state, CheckSucceeded).upstream; };

	RepoState state = trackingState();
	CHECK(upstreamText(state) == QStringLiteral("in sync with origin/main"));
	state.ahead = 3;
	CHECK(upstreamText(state) == QStringLiteral("3 to push to origin/main"));
	state.ahead = 0;
	state.behind = 4;
	CHECK(upstreamText(state) == QStringLiteral("4 behind origin/main"));

	state.upstreamGone = true;
	const CommitHeader gone = commitHeader(QStringLiteral("repo"), state, CheckSucceeded);
	CHECK(gone.upstream == QStringLiteral("upstream origin/main is gone"));
	CHECK(gone.upstreamDetail.startsWith(QStringLiteral("The upstream branch no longer exists")));

	RepoState withoutUpstream = trackingState();
	withoutUpstream.upstream.clear();
	CHECK(upstreamText(withoutUpstream) == QStringLiteral("no upstream"));
	withoutUpstream.unborn = true; // nothing to publish yet, so the missing upstream is not worth a word
	CHECK(upstreamText(withoutUpstream).isEmpty());
}

TEST_CASE("The push label carries the count and the unpushed subjects end with how many more there are", "[presentation]")
{
	RepoState state = trackingState();
	CommitHeader header = commitHeader(QStringLiteral("repo"), state, CheckSucceeded);
	CHECK(header.pushLabel == QStringLiteral("Push"));
	CHECK(header.unpushedSubjects.isEmpty());

	state.ahead = 3;
	state.unpushedSubjects = { QStringLiteral("newest"), QStringLiteral("older") };
	header = commitHeader(QStringLiteral("repo"), state, CheckSucceeded);
	CHECK(header.pushLabel == QStringLiteral("Push (3)"));
	CHECK(header.unpushedSubjects == QStringLiteral("newest\nolder\n... and 1 more"));
	CHECK(header.upstreamDetail == header.unpushedSubjects);
}

TEST_CASE("The header names the parent commit and how HEAD is detached or unborn", "[presentation]")
{
	const CommitHeader onBranch = commitHeader(QStringLiteral("repo"), trackingState(), CheckSucceeded);
	CHECK(onBranch.branch == QStringLiteral("main"));
	CHECK(onBranch.parent == QStringLiteral("Parent: Subject"));
	CHECK(onBranch.parentDetail == QStringLiteral("01234567 Subject"));
	CHECK(onBranch.title == QStringLiteral("repo [main] - GoodGit"));

	const CommitHeader detached = commitHeader(QStringLiteral("repo"), detachedState({}), CheckSucceeded);
	CHECK(detached.branch == QStringLiteral("detached HEAD at 01234567"));
	CHECK(detached.title == QStringLiteral("repo [detached] - GoodGit"));

	RepoState unborn;
	unborn.branch = QStringLiteral("main");
	unborn.unborn = true;
	const CommitHeader unbornHeader = commitHeader(QStringLiteral("repo"), unborn, CheckSucceeded);
	CHECK(unbornHeader.branch == QStringLiteral("main (no commits yet)"));
	CHECK(unbornHeader.parent.isEmpty());
	CHECK(unbornHeader.parentDetail.isEmpty());

	RepoState untitled = trackingState();
	untitled.headMessage.clear();
	CHECK(commitHeader(QStringLiteral("repo"), untitled, CheckSucceeded).parent == QStringLiteral("Parent: <no commit title>"));
}

TEST_CASE("A state that could not be read gets a strip ending in the front end's refresh hint", "[presentation]")
{
	CHECK(commitStrips(trackingState(), 0, Hints).readFailure.isEmpty());

	RepoState state = trackingState();
	state.readFailure = QStringLiteral("git status failed");
	const QString strip = commitStrips(state, 0, Hints).readFailure;
	CHECK(strip.contains(QStringLiteral("git status failed")));
	CHECK(strip.endsWith(QStringLiteral("until a refresh succeeds. REFRESH HINT.")));
}

TEST_CASE("The operation strip says what a commit takes or why none can be made", "[presentation]")
{
	CHECK(commitStrips(trackingState(), 0, Hints).operation.isEmpty());

	CHECK(commitStrips(stateInOperation(RepoOp::Merge, QStringLiteral("merge")), 0, Hints).operation
		== QStringLiteral("Merge in progress: all changes must be committed together."));
	CHECK(commitStrips(stateInOperation(RepoOp::Merge, QStringLiteral("merge")), 2, Hints).operation
		== QStringLiteral("Merge in progress: all changes must be committed together. 2 file(s) are still conflicted and must be marked resolved first."));

	CHECK(commitStrips(stateInOperation(RepoOp::Rebase, QStringLiteral("rebase"), QStringLiteral("git rebase --continue")), 0, Hints).operation
		== QStringLiteral("Rebase in progress: committing is disabled, since it is finished by continuing it (git rebase --continue). CONTINUE HINT."));

	CHECK(commitStrips(stateInOperation(RepoOp::Bisect, QStringLiteral("bisect")), 0, Hints).operation.startsWith(QStringLiteral("Bisect in progress")));
}

TEST_CASE("The new head strip shows only where a commit can be made", "[presentation]")
{
	RepoState state = trackingState();
	CHECK(commitStrips(state, 0, Hints).newHead.isEmpty());

	state.commitAddsHead = true;
	CHECK(commitStrips(state, 0, Hints).newHead.startsWith(QStringLiteral("Not at a head of 'main'")));

	state.op = RepoOp::Rebase;
	CHECK(commitStrips(state, 0, Hints).newHead.isEmpty());
}

TEST_CASE("The detached strip offers the candidates and says what a commit will do", "[presentation]")
{
	CHECK(commitStrips(trackingState(), 0, Hints).detached.isEmpty());

	const CommitStrips stuck = commitStrips(detachedState({}), 0, Hints);
	CHECK(stuck.detached.endsWith(QStringLiteral("Committing is blocked - check out a branch first.")));
	CHECK(stuck.reattachAction.isEmpty());

	const ReattachCandidate atHead{ .kind = ReattachCandidate::Kind::AtHead, .branch = QStringLiteral("main") };
	const CommitStrips one = commitStrips(detachedState({ atHead }), 0, Hints);
	CHECK(one.detached == QStringLiteral("Not on a branch. 'main' points here. Committing checks out 'main' first."));
	CHECK(one.reattachAction == QStringLiteral("Check out 'main'"));

	// A branch that has to move is offered, but a commit does not take it
	const ReattachCandidate move{ .kind = ReattachCandidate::Kind::Move, .branch = QStringLiteral("topic"), .upstream = QStringLiteral("origin/topic"),
		.headOnlyCommits = 2 };
	const CommitStrips onlyMove = commitStrips(detachedState({ move }), 0, Hints);
	CHECK(onlyMove.detached.endsWith(QStringLiteral("Committing is blocked until HEAD is on a branch.")));
	CHECK(onlyMove.reattachAction == QStringLiteral("Fast-forward 'topic' here"));

	const CommitStrips several = commitStrips(detachedState({ atHead, move }), 0, Hints);
	CHECK(several.detached == QStringLiteral("Not on a branch. 2 branches can take this commit without moving the working tree. "
		"Committing checks out 'main' first."));
	CHECK(several.reattachAction == QStringLiteral("Choose a branch..."));

	// A rebase detaches HEAD as a matter of course: its own strip explains
	RepoState rebasing = detachedState({ atHead });
	rebasing.op = RepoOp::Rebase;
	CHECK(commitStrips(rebasing, 0, Hints).detached.isEmpty());
}

TEST_CASE("Committing needs a checked row and a message and a state that was read with no mutation in flight", "[presentation]")
{
	ChangedFiles files;
	setTwoRows(files, /*modifiedChecked=*/true, /*untrackedChecked=*/false);
	const RepoState state = trackingState();

	const CommitControls ready = commitControls(state, files, /*messageIsBlank=*/false, {});
	CHECK(ready.canCommit);
	CHECK(ready.canCommitAndPush);
	CHECK(ready.checkedSummary == QStringLiteral("1 of 2 checked"));
	CHECK(ready.commitLabel == QStringLiteral("Commit 1 file(s)"));

	CHECK_FALSE(commitControls(state, files, /*messageIsBlank=*/true, {}).canCommit);
	CHECK_FALSE(commitControls(state, files, false, { .mutation = true }).canCommit);

	const CommitControls duringPush = commitControls(state, files, false, { .push = true });
	CHECK(duringPush.canCommit);
	CHECK_FALSE(duringPush.canCommitAndPush);
	CHECK_FALSE(duringPush.canPush);

	RepoState unread = state;
	unread.readFailure = QStringLiteral("failed");
	CHECK_FALSE(commitControls(unread, files, false, {}).canCommit);

	files.setRowChecked(0, false);
	CHECK_FALSE(commitControls(state, files, false, {}).canCommit);
}

TEST_CASE("A detached HEAD blocks committing unless a branch already points at it", "[presentation]")
{
	ChangedFiles files;
	setTwoRows(files, true, false);

	CHECK_FALSE(commitControls(detachedState({}), files, false, {}).canCommit);

	const ReattachCandidate move{ .kind = ReattachCandidate::Kind::Move, .branch = QStringLiteral("topic"), .headOnlyCommits = 2 };
	CHECK_FALSE(commitControls(detachedState({ move }), files, false, {}).canCommit);

	const ReattachCandidate atHead{ .kind = ReattachCandidate::Kind::AtHead, .branch = QStringLiteral("main") };
	CHECK(commitControls(detachedState({ atHead }), files, false, {}).canCommit);
}

TEST_CASE("HEAD can be put on a branch only where the detached strip offers that and no write is in flight", "[presentation]")
{
	ChangedFiles files;
	setTwoRows(files, true, false);
	const ReattachCandidate atHead{ .kind = ReattachCandidate::Kind::AtHead, .branch = QStringLiteral("main") };
	const RepoState detached = detachedState({ atHead });

	CHECK(commitControls(detached, files, false, {}).canReattach);
	CHECK_FALSE(commitControls(detached, files, false, { .push = true }).canReattach);
	CHECK_FALSE(commitControls(detached, files, false, { .mutation = true }).canReattach);
	CHECK_FALSE(commitControls(trackingState(), files, false, {}).canReattach);
	CHECK_FALSE(commitControls(detachedState({}), files, false, {}).canReattach);

	RepoState rebasing = detached;
	rebasing.op = RepoOp::Rebase;
	CHECK_FALSE(commitControls(rebasing, files, false, {}).canReattach);
}

TEST_CASE("The history-changing actions wait for a push and Continue waits for the conflicts", "[presentation]")
{
	ChangedFiles files;
	setTwoRows(files, true, false);
	const RepoState idle = trackingState();

	const CommitControls idleControls = commitControls(idle, files, false, {});
	CHECK(idleControls.canUndoLastCommit);
	CHECK_FALSE(idleControls.canAbortOperation);
	CHECK_FALSE(idleControls.canContinueOperation);
	CHECK_FALSE(commitControls(idle, files, false, { .push = true }).canUndoLastCommit);

	const RepoState rebasing = stateInOperation(RepoOp::Rebase, QStringLiteral("rebase"), QStringLiteral("git rebase --continue"));
	const CommitControls rebaseControls = commitControls(rebasing, files, false, {});
	CHECK(rebaseControls.canAbortOperation);
	CHECK(rebaseControls.canContinueOperation);
	CHECK_FALSE(rebaseControls.canCommit);

	ChangedFiles conflicted;
	conflicted.setEntries({ FileEntry{ .path = QStringLiteral("c.txt"), .type = ChangeType::Conflicted } }, /*mergeMode=*/true);
	CHECK_FALSE(commitControls(rebasing, conflicted, false, {}).canContinueOperation);
}

TEST_CASE("One-by-one push needs unpushed commits and an upstream that still exists", "[presentation]")
{
	const ChangedFiles files;
	RepoState state = trackingState();
	CHECK_FALSE(commitControls(state, files, true, {}).canPushOneByOne);

	state.ahead = 2;
	CHECK(commitControls(state, files, true, {}).canPushOneByOne);
	CHECK(commitControls(state, files, true, {}).canCheckIncoming);

	state.upstreamGone = true;
	CHECK_FALSE(commitControls(state, files, true, {}).canPushOneByOne);
	CHECK_FALSE(commitControls(state, files, true, {}).canCheckIncoming);
}

TEST_CASE("A merge commit is labelled with every file it takes", "[presentation]")
{
	ChangedFiles files;
	setTwoRows(files, true, false, /*mergeMode=*/true);

	CHECK(commitControls(stateInOperation(RepoOp::Merge, QStringLiteral("merge")), files, false, {}).commitLabel == QStringLiteral("Commit (1 files)"));
}

TEST_CASE("A selection of several rows offers each write action some row can take and no single-row action", "[presentation]")
{
	const RowActions actions = rowActionsFor({ FileEntry{ .path = QStringLiteral("new.txt"), .type = ChangeType::Untracked },
		FileEntry{ .path = QStringLiteral("added.txt"), .type = ChangeType::Added },
		FileEntry{ .path = QStringLiteral("conflict.txt"), .type = ChangeType::Conflicted } });

	CHECK(actions.add);
	CHECK(actions.unAdd);
	CHECK(actions.markResolved);
	CHECK(actions.deleteToTrash);
	CHECK(actions.discard); // the added and the conflicted row
	CHECK(actions.fileHistoryPaths == QStringList{ QStringLiteral("conflict.txt") });

	CHECK_FALSE(actions.addToIgnoreFile);
	CHECK_FALSE(actions.open);
	CHECK_FALSE(actions.edit);
	CHECK_FALSE(actions.showInFileManager);
	CHECK_FALSE(actions.nestedRepositoryHistory);
}

TEST_CASE("An empty selection offers no action", "[presentation]")
{
	const RowActions none = rowActionsFor({});
	CHECK_FALSE((none.add || none.unAdd || none.markResolved || none.addToIgnoreFile || none.deleteToTrash || none.discard));
	CHECK_FALSE((none.open || none.edit || none.showInFileManager || none.nestedRepositoryHistory));
	CHECK(none.fileHistoryPaths.isEmpty());
}

TEST_CASE("One untracked file can be added or ignored or deleted and has no changes to discard and no history", "[presentation]")
{
	const RowActions actions = rowActionsFor({ FileEntry{ .path = QStringLiteral("new.txt"), .type = ChangeType::Untracked } });

	CHECK(actions.add);
	CHECK(actions.addToIgnoreFile);
	CHECK(actions.deleteToTrash);
	CHECK(actions.open);
	CHECK(actions.edit);
	CHECK(actions.showInFileManager);

	CHECK_FALSE(actions.unAdd);
	CHECK_FALSE(actions.markResolved);
	CHECK_FALSE(actions.discard);
	CHECK_FALSE(actions.nestedRepositoryHistory);
	CHECK(actions.fileHistoryPaths.isEmpty());
}

TEST_CASE("A deleted row offers its history and discard and no action that needs the file on disk", "[presentation]")
{
	const RowActions actions = rowActionsFor({ FileEntry{ .path = QStringLiteral("gone.txt"), .type = ChangeType::Deleted } });

	CHECK(actions.discard);
	CHECK(actions.fileHistoryPaths == QStringList{ QStringLiteral("gone.txt") });

	CHECK_FALSE(actions.deleteToTrash);
	CHECK_FALSE(actions.open);
	CHECK_FALSE(actions.edit);
	CHECK_FALSE(actions.showInFileManager);
	CHECK_FALSE(actions.addToIgnoreFile);
}

TEST_CASE("File history is offered at a rename's old path and not for added or untracked files", "[presentation]")
{
	const RowActions actions = rowActionsFor({ FileEntry{ .path = QStringLiteral("new-name.txt"), .oldPath = QStringLiteral("old-name.txt"), .type = ChangeType::Renamed },
		FileEntry{ .path = QStringLiteral("modified.txt"), .type = ChangeType::Modified },
		FileEntry{ .path = QStringLiteral("added.txt"), .type = ChangeType::Added },
		FileEntry{ .path = QStringLiteral("new.txt"), .type = ChangeType::Untracked } });

	CHECK(actions.fileHistoryPaths == QStringList{ QStringLiteral("old-name.txt"), QStringLiteral("modified.txt") });
}

TEST_CASE("An untracked repository offers its own history and is neither added nor edited", "[presentation]")
{
	const RowActions actions = rowActionsFor({ FileEntry{ .path = QStringLiteral("nested"), .type = ChangeType::Untracked, .isUntrackedRepository = true } });

	CHECK(actions.nestedRepositoryHistory);
	CHECK(actions.open);
	CHECK(actions.showInFileManager);
	CHECK(actions.addToIgnoreFile);
	CHECK(actions.deleteToTrash);

	CHECK_FALSE(actions.add);
	CHECK_FALSE(actions.edit);
	CHECK_FALSE(actions.discard);
	CHECK(actions.fileHistoryPaths.isEmpty());
}

TEST_CASE("A submodule row offers discard for a moved pointer over clean content or alone for the changes inside it", "[presentation]")
{
	const FileEntry movedPointer{ .path = QStringLiteral("sub"), .isSubmodule = true, .pointerMoved = true };
	const FileEntry changesInside{ .path = QStringLiteral("dirty"), .isSubmodule = true, .content = SubmoduleContent::DirtyTracked };
	const FileEntry unreadable{ .path = QStringLiteral("unknown"), .isSubmodule = true, .pointerMoved = true, .content = SubmoduleContent::Unknown };

	const RowActions pointer = rowActionsFor({ movedPointer });
	CHECK(pointer.discard);
	CHECK(pointer.nestedRepositoryHistory);
	CHECK_FALSE(pointer.deleteToTrash);
	CHECK_FALSE(pointer.open);
	CHECK_FALSE(pointer.edit);
	CHECK_FALSE(pointer.showInFileManager);
	CHECK(pointer.fileHistoryPaths.isEmpty());

	CHECK(rowActionsFor({ changesInside }).discard);
	// The content discard is for one row: with another row selected, the submodule has nothing discardable
	CHECK_FALSE(rowActionsFor({ changesInside, FileEntry{ .path = QStringLiteral("new.txt"), .type = ChangeType::Untracked } }).discard);
	CHECK_FALSE(rowActionsFor({ unreadable }).discard);
}

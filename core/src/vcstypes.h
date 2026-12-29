#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <optional>
#include <stdint.h>
#include <vector>

// The VCS-neutral types the windows and models work with and every backend answers in

enum class VcsKind : uint8_t { Git, Mercurial };

// One repository nested in another: a git submodule, or a Mercurial subrepository. Git's word is used for
// both, as for every concept the two systems share; hg's survives only in the .hgsub parsers.
// The kind need not be the parent's - a git submodule may sit inside a Mercurial repository.
struct Submodule
{
	QString path; // relative to the repository that holds it
	VcsKind kind;

	[[nodiscard]] bool operator==(const Submodule&) const = default;
};

enum class ChangeType : uint8_t { Modified, Added, Untracked, Deleted, Renamed, TypeChanged, Conflicted };

// The views a filesystem change can make stale
enum class ChangeScope : uint8_t
{
	WorkingTree,    // the file rows: the working tree, and the state directories of the repositories nested in it
	StateDirectory, // every view, the history included: the refs, the checkout, the index
};

// A directory watched for changes
struct WatchedRoot
{
	QString path; // absolute, '/'-separated
	// WorkingTree: the repository root, or a directory outside it holding a file the listing reads. StateDirectory: a state directory.
	ChangeScope scope = ChangeScope::WorkingTree;
	bool recursive = true; // false: the directory's own entries alone

	[[nodiscard]] bool operator==(const WatchedRoot&) const = default;
};

// Each backend renders a scope into its own ignore syntax and knows where in its ignore file it belongs
enum class IgnoreScope : uint8_t
{
	ExactPath, // this one file, at this one place in the tree
	Extension, // any file with this extension, anywhere
	Name,      // any file with this name, anywhere; for a directory, any directory with this name
	Directory, // this directory and everything under it
};

// One offered way to exclude a path: what the menu shows and what gets written
struct IgnorePattern
{
	QString text;
	IgnoreScope scope = IgnoreScope::ExactPath;
};

struct LineCounts
{
	int added = 0;
	int removed = 0;
};

// One file as one commit changed it
struct CommitFileChange
{
	ChangeType type = ChangeType::Modified;
	QString path;    // the new path for renames
	QString oldPath; // renames only
	bool isSubmodule = false; // a submodule pointer rather than file content, so its diff is not the path's own
	// Submodule rows only: the commit the pointer moved to (or held before, if the change removed the
	// submodule). Where the submodule's own history opens.
	QString submoduleSha;
};

// A commit's hash as shown wherever the whole one does not fit
[[nodiscard]] inline QString shortSha(const QString& sha)
{
	return sha.left(8);
}

struct CommitRecord
{
	QString sha;
	// Mercurial's revision number: local to the clone and shifted by history rewrites. Git has none.
	std::optional<int> revision;
	QStringList parents; // more than one is a merge
	QString author;
	QString date;    // ISO 8601 with offset
	QString refs;    // "HEAD -> master, origin/master"; empty for most commits
	QString message; // the whole thing: subject line, blank line, body

	[[nodiscard]] QString subject() const { return message.section(QLatin1Char('\n'), 0, 0); }
	// Everything past the subject without the blank lines around it; the first line keeps its indentation
	[[nodiscard]] QString body() const
	{
		const qsizetype subjectEnd = message.indexOf(QLatin1Char('\n'));
		if (subjectEnd < 0)
			return {};

		qsizetype start = subjectEnd + 1;
		qsizetype end = message.size();
		while (end > start && message[end - 1].isSpace())
			--end;
		for (qsizetype i = start; i < end && message[i].isSpace(); ++i)
		{
			if (message[i] == QLatin1Char('\n'))
				start = i + 1;
		}
		return message.sliced(start, end - start);
	}

	// Required of a signal's argument type, and of a list of these in one: moc compiles a comparison for each
	[[nodiscard]] bool operator==(const CommitRecord&) const = default;
};

// One branch and the commit it points at, as the history's checkout menu offers it. Mercurial's bookmarks are
// its local branches; it keeps no remote-tracking ones.
struct BranchTip
{
	QString name; // "main", "origin/main"
	QString sha;
	bool remoteTracking = false;
	bool namedBranch = false; // hg: a named branch's head, not a bookmark
	QString localName; // remote-tracking only: the name a local branch tracking it takes
	bool current = false;             // local only: HEAD is on it
	bool checkedOutElsewhere = false; // local only: another worktree is on it, so this one cannot be
	QString upstream;                 // local only: the remote-tracking branch it tracks, "origin/main"; empty if it tracks none
	bool fastForwardable = false;     // local only: behind its upstream and not ahead of it
};

// Where a checkout puts HEAD and the working tree
struct CheckoutTarget
{
	enum class Kind : uint8_t
	{
		Branch,         // an existing local branch, or a Mercurial bookmark: HEAD goes on it
		TrackingBranch, // a new local branch at a remote-tracking branch's tip, tracking it: HEAD goes on it
		FastForward,    // an existing local branch, moved forward to the commit: HEAD goes on it
		Commit,         // the commit itself: git detaches HEAD; Mercurial updates with no bookmark active
	};

	Kind kind = Kind::Commit;
	QString branch;   // Branch, TrackingBranch, FastForward: the local branch
	QString upstream; // TrackingBranch: the remote-tracking branch, "origin/main"
	QString sha;      // the commit the working tree moves to
};

// The operation that owns HEAD, classified by how it must be finished and not by what its system calls it.
// Git's merge, cherry-pick and revert are finished by committing, so each has a value here.
// Unmodelled: an operation this app cannot carry through, under either system - git's am, hg's graft.
enum class RepoOp : uint8_t { None, Merge, CherryPick, Revert, Rebase, Bisect, Unmodelled };

// One unfinished operation as its own system names it, for the op strip to show. Display only: nothing above
// the boundary parses it.
struct OperationHint
{
	QString name;            // the operation's own command name: "graft" under hg, "am" under git
	// The command that finishes it, empty where committing does. Set exactly where continueOperation() can run
	// it, so the window offers Continue on this.
	QString continueCommand;
	// False where ending the operation keeps the commits it already made: git's sequencer past its first
	// commit is ended with --quit, which does not rewind.
	bool abortRewinds = true;
};

// Why the last commit cannot be undone. Decided here rather than in a backend: git and Mercurial refuse on
// the same grounds.
enum class UndoRefusal : uint8_t
{
	None,
	Unborn,              // no commit to undo
	Detached,            // no upstream to tell a pushed commit from an unpushed one
	OperationInProgress, // owns HEAD
	MergeCommit,         // would be left half undone
	RootCommit,          // nothing to move back to
	AlreadyPushed,       // the upstream would have the commit rewritten out from under it
	UpstreamGone,        // whether the commit was pushed cannot be checked against a ref that is gone
};

// A branch a detached HEAD can be put on without moving the working tree or orphaning a commit.
// A remote-tracking branch is related to HEAD when it contains HEAD, or, where none does, when it contains HEAD's fork point:
// the commit on HEAD's first-parent line where HEAD's unpublished commits, the ones no remote-tracking branch has, begin.
struct ReattachCandidate
{
	enum class Kind : uint8_t
	{
		AtHead, // an existing branch whose tip is HEAD: checked out
		Move,   // an existing branch whose upstream is related to HEAD, and which loses no commit by moving: moved to HEAD, then checked out
		Create, // a remote-tracking branch related to HEAD, its local name free: created at HEAD, tracking it
	};

	Kind kind = Kind::AtHead;
	QString branch;    // the local branch, existing or to be created
	QString upstream;  // Move, Create: the remote-tracking branch related to HEAD
	bool upstreamLacksHead = false; // Move, Create: the upstream is related through HEAD's fork point
	QString branchSha; // Move: the tip being replaced; the move fails if the branch no longer points there
	// Commits the ref has that HEAD lacks, and the reverse. The ref is the branch for Move, the upstream for Create.
	int refOnlyCommits = 0;
	int headOnlyCommits = 0;

	// The ref it attaches through already points at HEAD: no existing branch moves
	[[nodiscard]] bool tipIsHead() const { return refOnlyCommits == 0 && headOnlyCommits == 0; }
};

// A branch that would be a ReattachCandidate but for one thing
struct ReattachObstacle
{
	enum class Reason : uint8_t
	{
		Unpushed,            // its upstream is related to HEAD, but moving it would drop commits the upstream lacks
		CheckedOutElsewhere, // at HEAD or its upstream related to HEAD, but checked out in another worktree
		NameTaken,           // a remote-tracking branch is related to HEAD, but the local branch of its name tracks something else
	};

	Reason reason = Reason::Unpushed;
	QString branch;          // the local branch
	QString upstream;        // Unpushed, NameTaken: the remote-tracking branch related to HEAD
	bool upstreamLacksHead = false; // Unpushed, NameTaken: see ReattachCandidate::upstreamLacksHead
	int unpushedCommits = 0; // Unpushed
};

struct RepoState
{
	QString branch;      // empty when detached
	QString headSha;     // full sha of HEAD; empty when unborn
	QString headMessage; // HEAD's whole message, trimmed; empty when unborn
	int headParentCount = 0; // 0 for a root commit, more than one for a merge; read by lastCommitUndoRefusal()
	QString upstream;    // empty if none configured; hg: the path a push contacts
	// What an incoming check contacts, where that need not be `upstream`; empty: nothing to check. Read through incomingSource().
	// hg: `default`, also where a push contacts `default-push`.
	std::optional<QString> separateIncomingSource;
	int ahead = 0; // commits one push would send
	int behind = 0;
	// The branch `behind` was counted for; absent where a refresh counts it for whichever branch is checked out.
	// hg: only an incoming check counts it, for the branch checked out then.
	std::optional<QString> behindBranch;
	// The upstream is configured but its ref no longer resolves (deleted on the remote and pruned):
	// `ahead` and `behind` are then unknown, not zero
	bool upstreamGone = false;
	bool detached = false;
	bool unborn = false;
	// hg only: the parent has a child on the branch a commit lands on, so the commit adds another head to that branch
	bool commitAddsHead = false;
	RepoOp op = RepoOp::None;
	OperationHint opHint; // meaningful only while `op` is set

	// Filled only when detached; candidates in Kind order
	std::vector<ReattachCandidate> reattachCandidates;
	std::vector<ReattachObstacle> reattachObstacles;

	// Subjects of the commits the upstream has not seen, newest first; capped, `ahead` holds the true count
	QStringList unpushedSubjects;

	// Every submodule this repository declares, repo-relative and in path order - not only the ones with a
	// file list row. Their kind is the backend's to answer, through nestedRepositoryLocation().
	QStringList submodules;

	// Why the last refresh could not establish this state; empty when it could. When set, everything above
	// is from the last successful refresh and nothing may be acted on.
	QString readFailure;

	[[nodiscard]] bool known() const { return readFailure.isEmpty(); }
	[[nodiscard]] QString headSubject() const { return headMessage.section(QLatin1Char('\n'), 0, 0); }
	[[nodiscard]] const QString& incomingSource() const { return separateIncomingSource ? *separateIncomingSource : upstream; }
	// False once another branch than the one `behind` was counted for is checked out: `behind` is then unknown, not zero
	[[nodiscard]] bool behindIsForCheckedOutBranch() const { return !behindBranch || *behindBranch == branch; }
	[[nodiscard]] bool operationInProgress() const { return op != RepoOp::None; }
	// The conflict-resolution ops forbid a path-limited commit, so theirs takes every tracked change.
	// Bisect does not constrain the commit; committing during one is refused by commitControls() instead.
	[[nodiscard]] bool mergeCommitRequired() const { return op != RepoOp::None && op != RepoOp::Bisect; }
	// Whether a commit may be made at all, as against what one would take (above). The op strip gives the
	// reason: a bisect commit falls outside the search range, and a rebase or an Unmodelled operation is
	// finished by continuing it.
	// Bisect and rebase detach HEAD and neither reattaches, so the detached strip stays silent for them.
	[[nodiscard]] bool opBlocksCommit() const { return op == RepoOp::Bisect || op == RepoOp::Rebase || op == RepoOp::Unmodelled; }

	[[nodiscard]] UndoRefusal lastCommitUndoRefusal() const
	{
		if (unborn)
			return UndoRefusal::Unborn;
		if (detached)
			return UndoRefusal::Detached;
		if (operationInProgress())
			return UndoRefusal::OperationInProgress;
		if (headParentCount > 1)
			return UndoRefusal::MergeCommit;
		if (headParentCount == 0)
			return UndoRefusal::RootCommit;
		if (upstreamGone) // the counts below are unknown then
			return UndoRefusal::UpstreamGone;
		if (!upstream.isEmpty() && ahead == 0) // no upstream at all means nothing can have been pushed
			return UndoRefusal::AlreadyPushed;

		return UndoRefusal::None;
	}
};

// A worktree's content beyond the commit it is on, as a status command reports it
struct WorktreeDirtiness
{
	bool dirtyTracked = false; // any entry that is not purely untracked
	bool untracked = false;
};

// A submodule's own worktree content, as far as the parent could determine
enum class SubmoduleContent : uint8_t
{
	Clean,        // also the never-initialized case: an empty directory has nothing inside to lose
	Untracked,    // untracked files only - shown on the row, blocks nothing
	DirtyTracked, // modified tracked files inside
	Unknown,      // the status query inside failed; it may be dirty, so it counts as dirty
};

[[nodiscard]] inline SubmoduleContent submoduleContentOf(bool statusRead, WorktreeDirtiness dirtiness)
{
	if (!statusRead)
		return SubmoduleContent::Unknown;
	if (dirtiness.dirtyTracked)
		return SubmoduleContent::DirtyTracked;
	return dirtiness.untracked ? SubmoduleContent::Untracked : SubmoduleContent::Clean;
}

// One row of the file list: one path's delta from the last commit
struct FileEntry
{
	QString path;    // repo-relative, forward slashes; the new path for renames
	QString oldPath; // renames only
	ChangeType type = ChangeType::Modified;

	// Absent for untracked files, binary files and submodule pointer changes, and for every row when the
	// backend cannot count lines at all
	std::optional<LineCounts> lineCounts;

	bool isSubmodule = false;
	bool isUntrackedRepository = false; // untracked rows only: the path is a directory holding its own repository
	bool pointerMoved = false; // the recorded commit differs from HEAD's
	SubmoduleContent content = SubmoduleContent::Clean;

	// Committing the pointer and discarding it both walk over whatever is inside, so the same content blocks both
	[[nodiscard]] bool contentBlocksPointer() const
	{
		return content == SubmoduleContent::DirtyTracked || content == SubmoduleContent::Unknown;
	}
	// An untracked repository would be committed as a gitlink with no .gitmodules entry
	[[nodiscard]] bool committable() const
	{
		return !isUntrackedRepository && (!isSubmodule || (pointerMoved && !contentBlocksPointer()));
	}
	// Untracked files have nothing to restore to. A submodule with changes inside would be checked out over.
	// Row shape only: an operation in progress blocks discarding every row.
	[[nodiscard]] bool discardable() const
	{
		return isSubmodule ? committable() : type != ChangeType::Untracked;
	}
	// A submodule row whose content, not its pointer, is what there is to discard. Whether the pointer moved is
	// beside the point: the content blocks committing it either way.
	// Unreadable content is not offered: nothing is known about what would be destroyed.
	[[nodiscard]] bool contentDiscardable() const
	{
		return isSubmodule && content == SubmoduleContent::DirtyTracked;
	}
};

#pragma once

#include "pathcategory.h"
#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <vector>

class ChangedFiles;

// What a commit view shows of its repository beyond the rows, and what it lets the user do, computed from the state alone.
// The texts are the same in every front end; each one decides where they go.

// A gone upstream leaves the check's HEAD..@{upstream} nothing to resolve against
[[nodiscard]] bool incomingCheckPossible(const RepoState& state);

// The subject a commit is named by in the UI: a commit made with an empty message has none
[[nodiscard]] QString subjectOrPlaceholder(const QString& subject);

// Where the candidate's branch stands against HEAD, as a sentence
[[nodiscard]] QString reattachDescription(const ReattachCandidate& candidate);
// The candidate as an action, for a button or a dialog option
[[nodiscard]] QString reattachActionText(const ReattachCandidate& candidate);

// How to do, in one front end's own terms, what a shared text tells the user to do. Each is one complete sentence.
struct CommitHints
{
	QString refresh;           // how to refresh the view
	QString continueOperation; // how to continue the operation in progress
	QString markResolved;      // where to mark a conflicted file resolved
	QString openNestedRepository; // how to open the repository a submodule or untracked repository row stands for
};

// Where QFile::moveToTrash() puts a file, named as the platform's file manager shows it
[[nodiscard]] QString trashName();

// The last incoming check to finish in the view
struct IncomingCheck
{
	enum class Outcome : uint8_t { None, Succeeded, Failed };

	Outcome outcome = Outcome::None;
	QString error; // Failed: the reason
};

struct CommitHeader
{
	QString repositoryName;
	QString branch;           // the branch, or how HEAD is detached or unborn
	QString upstream;         // where the branch stands against its upstream; empty where there is nothing to say
	QString upstreamDetail;   // more on `upstream`: why it is gone, why the check failed, or the unpushed subjects
	QString pushLabel;        // the push action, with the count it would send
	QString unpushedSubjects; // one per line; empty when none
	QString parent;           // the commit a new one goes on; empty in an unborn repository
	QString parentDetail;     // its short hash and subject
	QString title;            // of the view as a whole
};

[[nodiscard]] CommitHeader commitHeader(const QString& repositoryName, const RepoState& state, const IncomingCheck& incomingCheck);

// The notices above the rows. An empty text is a strip that does not show.
struct CommitStrips
{
	QString readFailure;    // the state could not be read: what is shown is the last one that could
	QString operation;      // an operation is in progress: what a commit takes, or why none can be made
	QString newHead;        // hg: a commit here adds a head to the branch
	QString detached;       // HEAD is on no branch: the candidates to put it on, and what a commit will do
	QString reattachAction; // the action the detached strip offers; empty when no branch is a candidate
};

// `unresolvedConflicts`: the rows still reading Conflicted
[[nodiscard]] CommitStrips commitStrips(const RepoState& state, qsizetype unresolvedConflicts, const CommitHints& hints);

// Repository's write locks, as its mutationInFlight() and pushInFlight() report them
struct WriteLocks
{
	bool mutation = false;
	bool push = false;
};

struct CommitControls
{
	int checkedCount = 0;
	int checkableCount = 0;
	QString checkedSummary; // the two counts as a sentence
	CategorizedLineTotals checkedLineTotals;
	QString commitLabel;    // the commit action, with the number of files it takes

	bool canCommit = false;
	bool canCommitAndPush = false;
	bool canPush = false;
	bool canCheckIncoming = false;
	bool canPushOneByOne = false;
	bool canUndoLastCommit = false;
	bool canReattach = false;
	bool canAbortOperation = false;
	bool canContinueOperation = false;
};

[[nodiscard]] CommitControls commitControls(const RepoState& state, const ChangedFiles& files, bool messageIsBlank, WriteLocks locks);

// What the selected rows offer, from the rows alone: an action no selected row can take is not offered.
// Whether an offered action can run now is CommitSession's canActOnList() for the writing ones, canDiscard() for discard.
struct RowActions
{
	// The writing actions. A CommitSession flow that takes rows skips those it does not apply to.
	bool markResolved = false;
	bool add = false;
	bool unAdd = false;
	bool addToIgnoreFile = false; // one untracked row: Repository::ignorePatternsFor() gives the patterns to choose from
	bool deleteToTrash = false;
	bool discard = false;

	// Offered for one selected row only
	bool open = false; // with the system's handler for the path
	bool edit = false;
	bool showInFileManager = false;
	bool nestedRepositoryHistory = false;

	// The paths to show file history for: a rename's old path, none for a submodule or a file that is in no commit.
	// Empty: file history is not offered.
	QStringList fileHistoryPaths;
};

[[nodiscard]] RowActions rowActionsFor(const std::vector<FileEntry>& selection);

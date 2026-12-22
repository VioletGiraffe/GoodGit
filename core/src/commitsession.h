#pragma once

#include "changedfiles.h"
#include "commitpresentation.h"
#include "pushflow.h"
#include "repository.h"

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class ConsoleLog;
class UserPrompts;

// The commit message as its front end holds it: the text stays in the editor the user types into
class CommitMessageText
{
public:
	virtual ~CommitMessageText() = default;

	[[nodiscard]] virtual QString message() const = 0;
	// Replaces the whole text
	virtual void setMessage(const QString& text) = 0;
};

// One commit view without its UI: the rows with their check state, the flows that write to the repository, the push.
// Its front end shows the rows and the dialogs a flow opens, and calls a flow with copies of the rows to act on.
// Holds the mutation lock through each flow, so the view must not close while holdsWrite().
class CommitSession final : public QObject
{
public:
	// What a front end gives its session. The three objects must outlive the session.
	struct FrontEnd
	{
		UserPrompts& prompts;
		CommitMessageText& message;
		ConsoleLog& pushLog;
		CommitHints hints;
	};

	CommitSession(std::shared_ptr<Repository> repo, FrontEnd frontEnd);

	// Must be refilled by the front end on every Repository::refreshed, with the repository's files and RepoState::mergeCommitRequired()
	[[nodiscard]] ChangedFiles& files() { return _files; }
	[[nodiscard]] const ChangedFiles& files() const { return _files; }
	[[nodiscard]] PushFlow& push() { return _push; }

	// What the view shows beyond the rows: see commitpresentation.h
	[[nodiscard]] CommitHeader header(const IncomingCheck& incomingCheck) const;
	[[nodiscard]] CommitStrips strips() const;
	[[nodiscard]] CommitControls controls() const;
	// False while a mutation is in flight, and while the rows are only the last state that could be read
	[[nodiscard]] bool canActOnList() const;
	// False where canActOnList() is, and:
	//   during an operation - restoring a path to HEAD would drop the operation's result for it
	//   while a submodule discard plan is being built - a second plan's dialog could stack over the first's
	[[nodiscard]] bool canDiscard() const;
	// A flow of this session holds the mutation lock, or its push is running
	[[nodiscard]] bool holdsWrite() const;

	// The flows.
	// Only called while controls() allows the flow; those taking rows, while canActOnList(); discard(), while canDiscard().
	// `selection`: copies of the rows to act on, since a flow's dialog spins an event loop in which a refresh replaces the rows.
	// A row a flow does not apply to is skipped.

	// Commits the checked rows with the front end's message, which is cleared on success unless it was edited meanwhile
	void commit(bool pushAfterwards);
	// Puts a detached HEAD on a branch: any candidate, a branch moving included
	void reattachHead();
	// The undone commit's message goes to the front end if it holds none
	void undoLastCommit();
	void continueOperation();
	void abortOperation();
	void addToIndex(const std::vector<FileEntry>& selection);
	void unAdd(const std::vector<FileEntry>& selection);
	void markResolved(const std::vector<FileEntry>& selection);
	// To the trash, never a permanent delete. Submodules and rows already deleted are skipped.
	void deleteToTrash(const std::vector<FileEntry>& selection);
	// A lone submodule row with changes inside discards those, not its pointer
	void discard(const std::vector<FileEntry>& selection);
	void addPatternToIgnoreFile(const IgnorePattern& pattern);

private:
	using StateStamp = Repository::StateStamp;

	// The completion for a mutation with no follow-up work: ends the mutation, `errorTitle` on failure, refresh
	[[nodiscard]] Vcs::Answer<void> mutationDone(const QString& errorTitle);
	void showError(const QString& title, const QString& details);
	// True, after a notice, where the mutation lock is held.
	// For a flow about to write after its dialog, its query or the context menu that offered it: another flow can
	// take the lock while one of those is open.
	[[nodiscard]] bool blockedByMutationInFlight();

	void confirmUntrackedThenCommit(bool pushAfterwards, StateStamp decisionStamp);
	// Always calls back, refusal included: the caller is mid-commit and has to end its flow either way
	void reattachHeadForCommit(std::function<void(bool reattached)> onDone);
	// The only candidate, or the one picked from several. Empty when the dialog is dismissed or the state moved meanwhile.
	[[nodiscard]] std::optional<ReattachCandidate> chooseReattachCandidate(std::vector<ReattachCandidate> candidates, const StateStamp& stamp);
	void doCommit(bool pushAfterwards, StateStamp decisionStamp);
	// Only called once undoLastCommit()'s refresh has completed, with the mutation held: every refusal is decided on that state
	void confirmThenUndoLastCommit();
	// Builds the plan asynchronously, confirms, then writes
	void discardSubmoduleContent(const FileEntry& submodule);
	// The write half: only called with a confirmed plan that carries no refusal
	void startSubmoduleContentDiscard(const QString& path, const SubmoduleDiscardPlan& plan);

private:
	const std::shared_ptr<Repository> _repo;
	UserPrompts& _prompts;
	CommitMessageText& _message;
	const CommitHints _hints;
	ChangedFiles _files;
	PushFlow _push;
	bool _discardPlanInFlight = false;
};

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
	// A flow of this session holds the mutation lock, or its push is running
	[[nodiscard]] bool holdsWrite() const;

	// The flows.
	// Only called while controls() allows the flow, and for those taking rows, while canActOnList().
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

	// A submodule discard plan is being built. A view offers no discard meanwhile: a second plan's dialog could stack over the first's.
	[[nodiscard]] bool discardPlanInFlight() const { return _discardPlanInFlight; }

private:
	using StateStamp = Repository::StateStamp;

	// The completion for a mutation with no follow-up work: ends the mutation, `errorTitle` on failure, refresh
	[[nodiscard]] Vcs::Answer<void> mutationDone(const QString& errorTitle);
	void showError(const QString& title, const QString& details);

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

// Untracked files have nothing to restore to. A submodule with changes inside would be checked out over.
// Row shape only: an operation in progress blocks discarding every row, and each caller must gate on it.
[[nodiscard]] bool discardable(const FileEntry& entry);

// A submodule row whose content, not its pointer, is what there is to discard. Whether the pointer moved is
// beside the point: the content blocks committing it either way.
// Unreadable content is not offered: nothing is known about what would be destroyed.
[[nodiscard]] bool contentDiscardable(const FileEntry& entry);

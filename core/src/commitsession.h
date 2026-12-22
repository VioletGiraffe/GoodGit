#pragma once

#include "changedfiles.h"
#include "commitpresentation.h"
#include "incomingchecks.h"
#include "pushflow.h"
#include "repository.h"
#include "rowdiffs.h"

DISABLE_COMPILER_WARNINGS
#include <QFile>
#include <QString>
#include <QStringList>
#include <QTimer>
RESTORE_COMPILER_WARNINGS

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class ConsoleLog;
class DiffDisplay;
class UserPrompts;
class ViewActivity;

// The commit message as its front end holds it: the text stays in the editor the user types into
class CommitMessageText
{
public:
	virtual ~CommitMessageText() = default;

	[[nodiscard]] virtual QString message() const = 0;
	// Replaces the whole text
	virtual void setMessage(const QString& text) = 0;
};

// One commit view without its UI: the rows with their check state, what its diff display shows for the row the
// view is on, the flows that write to the repository, the push, the checks for incoming commits.
// Takes in every refresh of its repository. Its front end decides when one runs (RefreshScheduler).
// Its front end shows the rows and the dialogs a flow opens, and calls a flow with copies of the rows to act on.
// Holds the mutation lock through each flow, so the view must not close while holdsWrite().
class CommitSession final : public QObject
{
	Q_OBJECT

public:
	// What a front end gives its session. The five objects must outlive the session.
	struct FrontEnd
	{
		UserPrompts& prompts;
		CommitMessageText& message;
		ConsoleLog& pushLog;
		DiffDisplay& diffDisplay;
		const ViewActivity& activity;
		CommitHints hints;
		// Moves the file or directory at an absolute path to the trash; false where it could not.
		// Replaceable: no test may reach the real trash.
		std::function<bool(const QString& path)> moveToTrash = [](const QString& path) { return QFile::moveToTrash(path); };
	};

	CommitSession(std::shared_ptr<Repository> repo, FrontEnd frontEnd);

	// Every refresh replaces its rows, between rowsAboutToChange() and refreshed()
	[[nodiscard]] ChangedFiles& files() { return _files; }
	[[nodiscard]] const ChangedFiles& files() const { return _files; }
	[[nodiscard]] PushFlow& push() { return _push; }
	// What the diff display shows: the front end tells it the row its file list is on
	[[nodiscard]] RowDiffs& diffs() { return _diffs; }
	// The checks of the upstream for incoming commits: header() shows the last one's outcome
	[[nodiscard]] IncomingChecks& incoming() { return _incoming; }

	// What the view shows beyond the rows: see commitpresentation.h
	[[nodiscard]] CommitHeader header() const;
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

	// For a view that is closing: stores the front end's message with the commit it was written against. Where the message is
	// blank, removes the stored one if this session stored or restored it: another front end can have stored one meanwhile.
	// The next session on this repository hands it to its front end from its first refresh that reads the state, if
	// that commit is still HEAD and the front end holds no message.
	void saveDraft();
	// For a view that can end without closing, such as one in a terminal whose connection drops: called after every change of
	// the front end's message, setMessage() included. The message is then stored as by saveDraft() a moment later, and again
	// after HEAD moves.
	void messageEdited();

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
	// Gives a program the front end's terminal until it exits: its exit code, or why it did not start
	using RunInTerminal = std::function<std::expected<int, QString>(const QString& program, const QStringList& arguments, const QString& workDir)>;
	// continueOperation() with its commands run in a terminal, where their editor works.
	// The front end's message, if it holds one, is what the editor opens on for a step that waits for a message; it is cleared once used.
	void continueOperationInTerminal(RunInTerminal runInTerminal);
	void abortOperation();
	void addToIndex(const std::vector<FileEntry>& selection);
	void unAdd(const std::vector<FileEntry>& selection);
	void markResolved(const std::vector<FileEntry>& selection);
	// To the trash, never a permanent delete. Submodules and rows already deleted are skipped.
	void deleteToTrash(const std::vector<FileEntry>& selection);
	// A lone submodule row with changes inside discards those, not its pointer
	void discard(const std::vector<FileEntry>& selection);
	void addPatternToIgnoreFile(const IgnorePattern& pattern);

signals:
	// A refresh is about to replace the rows: the last moment to read what the view holds of the old ones.
	// Before ChangedFiles::rowsAboutToBeReplaced(), so before a model over the rows starts its own change.
	void rowsAboutToChange();
	// A refresh was taken in: the rows are the new ones, and header(), strips() and controls() may all differ
	void refreshed();
	// controls() may differ: a write lock or a check mark changed
	void controlsChanged();

private:
	using StateStamp = Repository::StateStamp;

	void takeInRefresh();
	void storeDraftSoon();
	// Only called from the first refresh that read the state: before it there is no parent commit to compare against
	void restoreDraftIfParentUnchanged();

	// The completion for a mutation with no follow-up work: ends the mutation, `errorTitle` on failure, refresh
	[[nodiscard]] Vcs::Answer<void> mutationDone(const QString& errorTitle);
	void showError(const QString& title, const QString& details);
	// True, after a notice, where the mutation lock is held.
	// For a flow about to write after its dialog, its query or the context menu that offered it: another flow can
	// take the lock while one of those is open.
	[[nodiscard]] bool blockedByMutationInFlight();
	// The same for a flow that a push blocks too
	[[nodiscard]] bool blockedByWriteInFlight();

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
	const std::function<bool(const QString& path)> _moveToTrash;
	ChangedFiles _files;
	PushFlow _push;
	RowDiffs _diffs;
	IncomingChecks _incoming;
	bool _discardPlanInFlight = false;
	// A refresh has read the state. Before that there is no parent commit to judge a draft by.
	bool _stateWasRead = false;
	bool _keepsDraftStored = false; // messageEdited() was called
	QTimer _draftTimer; // not restarted by further edits: text typed without a pause is stored too
	std::optional<QString> _parentOfStoredDraft; // HEAD at the last saveDraft(), a blank message's included
	bool _storedDraftIsOwn = false; // this session stored or restored the draft in the settings
};

#pragma once

#include "changedfiles.h"
#include "commitpresentation.h"
#include "pushflow.h"
#include "repository.h"

#include <memory>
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
	// `selection`: copies of the rows to act on, since a flow's dialog spins an event loop in which a refresh replaces the rows.
	// A row a flow does not apply to is skipped.

	void continueOperation();
	void abortOperation();
	void addToIndex(const std::vector<FileEntry>& selection);
	void unAdd(const std::vector<FileEntry>& selection);
	void markResolved(const std::vector<FileEntry>& selection);
	void addPatternToIgnoreFile(const IgnorePattern& pattern);

private:
	// The completion for a mutation with no follow-up work: ends the mutation, `errorTitle` on failure, refresh
	[[nodiscard]] Vcs::Answer<void> mutationDone(const QString& errorTitle);
	void showError(const QString& title, const QString& details);

private:
	const std::shared_ptr<Repository> _repo;
	UserPrompts& _prompts;
	CommitMessageText& _message;
	const CommitHints _hints;
	ChangedFiles _files;
	PushFlow _push;
};

#pragma once

#include "commitpresentation.h"
#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QElapsedTimer>
#include <QObject>
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <expected>
#include <memory>
#include <stdint.h>
#include <vector>

class Repository;
class ViewActivity;

// How many incoming commits one repository lists; its count covers them all
inline constexpr int MaxListedIncomingCommits = 200;

// When a commit view checks its upstream for incoming commits, and what its last check found.
// A check is due when the view opens, on setDue(), and when the view is activated a while after its last check:
// the change watch cannot see the remote.
// A due check starts at that activation or from the next refresh, once the state has an upstream to check; never
// while another is in flight or a push runs.
// Where a check counts for one branch (RepoState::behindBranch), checking out another voids the last outcome and makes a check due.
class IncomingChecks final : public QObject
{
	Q_OBJECT

public:
	// `activity` must outlive this object
	IncomingChecks(std::shared_ptr<Repository> repo, const ViewActivity& activity);

	// The last check to finish; none while its count is for another branch than the state's.
	// A header shows no count before a check has succeeded.
	[[nodiscard]] IncomingCheck lastOutcome() const { return succeededForAnotherBranch() ? IncomingCheck{} : _lastOutcome; }
	[[nodiscard]] bool inFlight() const { return _inFlight; }

	// For the user's refresh, and the end of a push: the refresh that follows starts the check
	void setDue() { _due = true; }
	// The user's own check: a credential helper may show its sign-in window. Joins the check in flight, if any.
	// Only called while CommitControls::canCheckIncoming.
	void checkNow();

	// Only called by CommitSession, from each refresh
	void refreshTaken();

signals:
	// A check finished: lastOutcome() is its outcome.
	// `commits`: at most MaxListedIncomingCommits, newest first; RepoState::behind counts them all.
	void finished(const std::expected<std::vector<CommitRecord>, QString>& commits);

private:
	void start(bool interactive);
	void takeAnswer(const std::expected<std::vector<CommitRecord>, QString>& commits);
	// A background check, where one is due, none is running and the state has an upstream to check
	void startIfDue();
	[[nodiscard]] bool succeededForAnotherBranch() const;

private:
	const std::shared_ptr<Repository> _repo;
	IncomingCheck _lastOutcome;
	bool _inFlight = false;
	uint64_t _generationAtStart = 0; // Repository::refreshGeneration() when the last check started
	bool _due = true;
	QElapsedTimer _sinceLastCheck; // started by every check
	// A refresh has read the state. An activation before that starts no check.
	bool _stateWasRead = false;
};

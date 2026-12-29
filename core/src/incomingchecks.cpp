#include "incomingchecks.h"
#include "refreshscheduler.h"
#include "repository.h"

#include "assert/advanced_assert.h"

#include <utility>

namespace {

// An activation sooner than this after the last check starts none: switching windows would fetch every time
constexpr qint64 CheckIntervalMs = 60'000;

} // namespace

IncomingChecks::IncomingChecks(std::shared_ptr<Repository> repo, const ViewActivity& activity) :
	_repo{ std::move(repo) }
{
	connect(&activity, &ViewActivity::activated, this, [this] {
		if (_sinceLastCheck.isValid() && _sinceLastCheck.elapsed() < CheckIntervalMs)
			return;

		_due = true;
		if (_stateWasRead)
			startIfDue();
	});
}

void IncomingChecks::checkNow()
{
	if (!_inFlight)
		start(/*interactive=*/true);
}

void IncomingChecks::refreshTaken()
{
	if (succeededForAnotherBranch())
	{
		_lastOutcome = {};
		if (!_inFlight) // takeAnswer() decides about the one in flight: it may be for this branch already
			_due = true;
	}
	startIfDue();
	_stateWasRead |= _repo->state().known();
}

void IncomingChecks::start(bool interactive)
{
	assert_r(!_inFlight);
	_inFlight = true;
	_sinceLastCheck.start();
	_generationAtStart = _repo->refreshGeneration();

	// Never detached here: a detached HEAD has no upstream, and no check starts without one
	_repo->checkIncoming(interactive, /*detachedHeadBranch=*/{}, MaxListedIncomingCommits, this,
		[this](const std::expected<std::vector<CommitRecord>, QString>& commits) { takeAnswer(commits); });
}

void IncomingChecks::takeAnswer(const std::expected<std::vector<CommitRecord>, QString>& commits)
{
	_inFlight = false;

	// The check reads the branch itself, so its branch and the state's differ when another was checked out in between:
	//   a refresh since the check started - the state is the newer of the two, so the answer is outdated and a new check replaces it
	//   none - the check is the newer one. The refresh still to come reads its branch, and the answer then counts.
	const bool countedForAnotherBranch = commits && !_repo->state().behindIsForCheckedOutBranch();
	if (countedForAnotherBranch && _repo->refreshGeneration() != _generationAtStart)
	{
		_due = true;
		startIfDue();
		if (_inFlight || _repo->pushInFlight()) // the refresh after the push starts the check
			return;
	}

	_lastOutcome = { commits ? IncomingCheck::Outcome::Succeeded : IncomingCheck::Outcome::Failed, commits ? QString{} : commits.error() };
	emit finished(commits);
}

bool IncomingChecks::succeededForAnotherBranch() const
{
	return _lastOutcome.outcome == IncomingCheck::Outcome::Succeeded && !_repo->state().behindIsForCheckedOutBranch();
}

void IncomingChecks::startIfDue()
{
	// A push in flight: the refresh after it starts the check
	if (!_due || _inFlight || _repo->pushInFlight() || !incomingCheckPossible(_repo->state()))
		return;

	_due = false;
	start(/*interactive=*/false);
}

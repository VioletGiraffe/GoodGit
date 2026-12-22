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
	startIfDue();
	_stateWasRead |= _repo->state().known();
}

void IncomingChecks::start(bool interactive)
{
	assert_r(!_inFlight);
	_inFlight = true;
	_sinceLastCheck.start();

	// Never detached here: a detached HEAD has no upstream, and no check starts without one
	_repo->checkIncoming(interactive, /*detachedHeadBranch=*/{}, MaxListedIncomingCommits, this,
		[this](std::expected<std::vector<CommitRecord>, QString> commits) {
			_inFlight = false;
			_lastOutcome = { commits ? IncomingCheck::Outcome::Succeeded : IncomingCheck::Outcome::Failed, commits ? QString{} : commits.error() };
			emit finished(commits);
		});
}

void IncomingChecks::startIfDue()
{
	// A push in flight: the refresh after it starts the check
	if (!_due || _inFlight || _repo->pushInFlight() || !incomingCheckPossible(_repo->state()))
		return;

	_due = false;
	start(/*interactive=*/false);
}

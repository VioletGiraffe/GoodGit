#include "refreshscheduler.h"
#include "repository.h"
#include "repositorywatcher.h"

#include <chrono>
#include <utility>

namespace {

// After the last change of a burst: one refresh per save, checkout or build step
constexpr std::chrono::milliseconds ChangeSettleDelay{ 300 };
// After the first change of a burst that does not settle
constexpr std::chrono::milliseconds ChangeMaxDelay{ 2'000 };

} // namespace

RefreshScheduler::RefreshScheduler(const ViewActivity& activity, Repository& repository, std::initializer_list<ChangeScope> scopes, std::function<void()> refreshView) :
	_activity{ activity },
	_repository{ repository },
	_run{ std::move(refreshView) },
	_subscription{ repository.subscribeToChanges(scopes) }
{
	_settleTimer.setSingleShot(true);
	_settleTimer.setInterval(ChangeSettleDelay);
	_maxDelayTimer.setSingleShot(true);
	_maxDelayTimer.setInterval(ChangeMaxDelay);
	connect(&_settleTimer, &QTimer::timeout, this, &RefreshScheduler::runIfPending);
	connect(&_maxDelayTimer, &QTimer::timeout, this, &RefreshScheduler::runIfPending);

	// Active or not: the view shows nothing until its first refresh
	connect(_subscription.get(), &ChangeSubscription::ready, this, [this] {
		_ready = true;
		run();
	});
	connect(_subscription.get(), &ChangeSubscription::changed, this, &RefreshScheduler::markPending);
	// A change before the loss may have gone unreported
	connect(_subscription.get(), &ChangeSubscription::trustLost, this, &RefreshScheduler::markPending);
	// Delayed, not run: the write's own view refreshes as the write ends, which clears this
	connect(&_repository, &Repository::writeStateChanged, this, &RefreshScheduler::schedule);

	connect(&_activity, &ViewActivity::activated, this, [this] {
		if (!_ready)
			return;
		_subscription->rearmIfStopped();
		runIfPending();
	});
	connect(&_activity, &ViewActivity::deactivated, this, [this] {
		if (_ready && !_subscription->trusted())
			_pending = true;
	});
}

RefreshScheduler::~RefreshScheduler() = default;

void RefreshScheduler::cancelPending()
{
	_pending = false;
	_settleTimer.stop();
	_maxDelayTimer.stop();
}

void RefreshScheduler::markPending()
{
	_pending = true;
	schedule();
}

void RefreshScheduler::schedule()
{
	if (!_pending || !canRun())
		return;

	_settleTimer.start();
	if (!_maxDelayTimer.isActive())
		_maxDelayTimer.start();
}

void RefreshScheduler::runIfPending()
{
	if (_pending && canRun())
		run();
}

void RefreshScheduler::run()
{
	cancelPending();
	_run();
}

bool RefreshScheduler::canRun() const
{
	return _activity.isActive() && !_repository.writeInFlight();
}

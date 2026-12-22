#pragma once

#include "vcstypes.h"

DISABLE_COMPILER_WARNINGS
#include <QObject>
#include <QTimer>
RESTORE_COMPILER_WARNINGS

#include <functional>
#include <initializer_list>
#include <memory>

class ChangeSubscription;
class Repository;

// Whether a view is the one its user is working in, as its front end defines that
class ViewActivity : public QObject
{
	Q_OBJECT

public:
	// Must be false while a dialog is open over the view: a refresh must not land inside a write flow's confirmation
	[[nodiscard]] virtual bool isActive() const = 0;

signals:
	void activated();
	void deactivated();
};

// When a view's refresh runs, driven by its repository's change watch (doc/refresh.md):
// - a reported change leaves the refresh pending until the view is active with no write in flight; it then runs once the changes settle;
// - the first refresh runs once the watch is set up;
// - while the watch cannot be trusted, every activation refreshes.
class RefreshScheduler final : public QObject
{
public:
	// `activity` must outlive this object
	RefreshScheduler(const ViewActivity& activity, Repository& repository, std::initializer_list<ChangeScope> scopes, std::function<void()> refreshView);
	~RefreshScheduler() override;

	// A refresh the view started itself reads every change reported so far
	void cancelPending();

private:
	void markPending();
	// Starts the delays where the refresh is pending and may run
	void schedule();
	void runIfPending();
	void run();
	[[nodiscard]] bool canRun() const;

	const ViewActivity& _activity;
	Repository& _repository;
	const std::function<void()> _run;
	std::unique_ptr<ChangeSubscription> _subscription;
	QTimer _settleTimer;   // restarted by every change
	QTimer _maxDelayTimer; // started by the first change: a build that never settles still refreshes
	bool _ready = false;   // the subscription's ready() came
	bool _pending = false;
};

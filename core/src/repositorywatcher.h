#pragma once

#include "vcsprocess.h"
#include "vcstypes.h"

#include "directory_watcher.hpp" // thin_io

DISABLE_COMPILER_WARNINGS
#include <QObject>
#include <QPointer>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <atomic>
#include <memory>
#include <optional>
#include <stdint.h>
#include <vector>

#ifdef Q_OS_WIN
class QWinEventNotifier;
#else
class QSocketNotifier;
#endif

class Repository;
class RepositoryWatcher;

// One window's interest in its repository's changes: see Repository::subscribeToChanges()
class ChangeSubscription final : public QObject
{
	Q_OBJECT

public:
	~ChangeSubscription() override;

	// False where a change may go unreported: a watch stopped or failed, the directories to watch are being read again, or a
	// remote volume may never notify.
	// Read at ready(); trustLost() and trustRestored() report the changes after it.
	[[nodiscard]] bool trusted() const;
	// Watches again what stopped or failed to be watched. Only called as the window activates: an eject that stopped the
	// watch has finished or failed by then, and an earlier handle would block it.
	void rearmIfStopped();

signals:
	// Emitted once, after subscribeToChanges() returns, when the watch is set up or has failed to be: a refresh that
	// starts after it misses nothing.
	void ready();
	// Something in the scopes subscribed to changed, or may have: a watch stopped, or was set up again after a stop or a failure,
	// the directories to watch were read again, or a directory was ignored until the last refresh. Only after ready().
	void changed();
	void trustLost();
	void trustRestored();

private:
	friend class RepositoryWatcher;
	ChangeSubscription(RepositoryWatcher& watcher, bool workingTree, bool stateDirectory);

	QPointer<RepositoryWatcher> _watcher; // null once the repository is gone
	const bool _workingTree;
	const bool _stateDirectory;
	bool _readyQueued = false;
	bool _ready = false; // ready() was emitted
};

// One armed thin_io watch, and the notifier that waits on its handle in the GUI thread's event loop
class DirectoryWatch final : public QObject
{
	Q_OBJECT

public:
	// Only constructed on the GUI thread, which the notifier belongs to
	// abortWalks: the watcher's watch_options::abort_walks
	DirectoryWatch(thin_io::directory_watcher watcher, std::shared_ptr<const std::atomic<bool>> abortWalks, QStringList excludedDirectories);
	~DirectoryWatch() override;

	[[nodiscard]] bool partialCoverage() const;
	// Relative to the root. Returns the previous ones that the new list leaves out.
	[[nodiscard]] QStringList setExcludedDirectories(const QStringList& relativePaths);
	// Emits what is pending, if anything. Also the notifier's slot: the handle stays signalled until drained.
	void readEvents();

signals:
	// A read that fails arrives as a `stopped` event. A slot must not destroy this watch: the notifier is emitting.
	void eventsRead(const std::vector<thin_io::watch_event>& events);

private:
	// Declared before the watcher, so destroyed after it: the watcher reads it
	std::shared_ptr<const std::atomic<bool>> _abortWalks;
	thin_io::directory_watcher _watcher;
	QStringList _excludedDirectories;
#ifdef Q_OS_WIN
	using Notifier = QWinEventNotifier;
#else
	using Notifier = QSocketNotifier;
#endif
	std::unique_ptr<Notifier> _notifier; // declared after the watcher, so destroyed first: it waits on the watcher's handle
};

// The watches on one repository's roots, owned by its Repository, shared by every window on it.
// Watches the working tree only while a subscription wants it, and the state directories in it alone otherwise.
// A watch is set up on the thread pool: placing a watch per directory of a large tree (Linux) would stall the GUI.
class RepositoryWatcher final : public QObject
{
public:
	explicit RepositoryWatcher(Repository& repository);
	~RepositoryWatcher() override;

	[[nodiscard]] std::unique_ptr<ChangeSubscription> subscribe(bool workingTree, bool stateDirectory);
	// Reports the changes the operating system has queued without waiting for the notifiers: a refresh starting now
	// reads them, so a window's pending refresh is that one
	void readPendingChanges();

private:
	friend class ChangeSubscription;

	struct Watch
	{
		WatchedRoot root;
		std::shared_ptr<DirectoryWatch> watch;
	};

	// A slot connected to a subscription's signal may end that subscription, or another
	using Subscriptions = std::vector<QPointer<ChangeSubscription>>;

	struct ChangedScopes
	{
		bool workingTree = false;
		bool stateDirectory = false;
		bool roots = false; // watchedRoots() may answer differently
	};

	// An arm not answered yet
	struct PendingArm
	{
		WatchedRoot root;
		std::shared_ptr<std::atomic<bool>> abortWalks; // the arm's watch_options::abort_walks
	};

	void unsubscribe(const ChangeSubscription* subscription);
	void rearmIfStopped();

	// Brings the watches in line with the subscriptions. Never called while busy().
	void updateWatches();
	void queryRoots();
	// Untrusted until the new answer is watched. Waits for the query or the arms under way.
	void queryChangedRoots();
	[[nodiscard]] std::vector<WatchedRoot> neededRoots() const;
	// Arms the needed roots not watched yet; finishArming() runs once every arm has answered
	void armNeededRoots();
	// Adopts the app-wide shared watch at once where one holds the root
	void armRoot(const WatchedRoot& root);
	void adoptWatch(const WatchedRoot& root, std::shared_ptr<DirectoryWatch> watch);
	void finishArming();
	// Only called when the answers of the pending arms will be dropped: ends their walks
	void abortPendingArms();
	// Ends the walks of the pending arms whose root is no longer needed; their answers are dropped when they come
	void abortArmsNotNeeded();
	// The changes the released watches had not reported yet
	[[nodiscard]] ChangedScopes releaseWatchesExcept(const std::vector<WatchedRoot>& needed);
	void releaseWatchAt(size_t index);
	[[nodiscard]] bool isWatched(const WatchedRoot& root) const;

	[[nodiscard]] ChangedScopes changedScopes(const WatchedRoot& root, const std::vector<thin_io::watch_event>& events) const;
	static void reportChanged(const Subscriptions& subscriptions, ChangedScopes scopes);
	void onEvents(const WatchedRoot& root, const std::vector<thin_io::watch_event>& events);
	void applyExclusions();
	[[nodiscard]] QStringList exclusionsUnder(const WatchedRoot& root) const;
	void updateTrust();
	[[nodiscard]] Subscriptions guardedSubscriptions() const;
	[[nodiscard]] bool busy() const { return _rootsQueryRunning || !_pendingArms.empty(); }

	Repository& _repository;
	std::vector<ChangeSubscription*> _subscriptions;

	std::optional<std::vector<WatchedRoot>> _roots; // the last watchedRoots() answer; empty after a failed one
	Vcs::Query _rootsQuery;
	bool _rootsQueryRunning = false;
	std::vector<Watch> _watches;
	std::vector<PendingArm> _pendingArms;
	uint64_t _generation = 0; // an arm answering for an older generation is dropped: every subscription left meanwhile

	bool _armAgain = false; // the subscriptions changed, or the roots may have, while busy
	// A needed root stopped or failed to arm, or the roots may be others by now: changes are missed until an arming succeeds
	bool _rootsMissing = false;
	bool _trusted = false;
};

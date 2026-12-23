#include "repositorywatcher.h"
#include "repository.h"

#include "assert/advanced_assert.h"
#include "qt_paths.hpp" // thin_io

DISABLE_COMPILER_WARNINGS
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QSet>
#include <QThreadPool>
#ifdef Q_OS_WIN
#include <QWinEventNotifier>
#else
#include <QSocketNotifier>
#endif
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <map>
#include <utility>

namespace {

[[nodiscard]] thin_io::native_string nativeString(const QString& path)
{
#ifdef Q_OS_WIN
	return path.toStdWString();
#else
	return QFile::encodeName(path).toStdString();
#endif
}

[[nodiscard]] std::vector<thin_io::native_string> nativeStrings(const QStringList& paths)
{
	std::vector<thin_io::native_string> strings;
	strings.reserve(static_cast<size_t>(paths.size()));
	for (const QString& path : paths)
		strings.push_back(nativeString(path));
	return strings;
}

// Relative to the watched root, '/'-separated
[[nodiscard]] QString changedPath(const thin_io::native_string& nativePath)
{
	QString path = thin_io::to_qstring(nativePath);
#ifdef Q_OS_WIN
	path.replace(QLatin1Char('\\'), QLatin1Char('/'));
#endif
	return path;
}

// The non-recursive watches by path, shared by every repository listing one: the global excludes file's directory is
// the same for all of them, and Linux allots each user a limited number of inotify instances.
[[nodiscard]] std::map<QString, std::weak_ptr<DirectoryWatch>>& sharedDirectoryWatches()
{
	static std::map<QString, std::weak_ptr<DirectoryWatch>> watches;
	return watches;
}

// Null where no repository holds one
[[nodiscard]] std::shared_ptr<DirectoryWatch> sharedDirectoryWatch(const QString& path)
{
	const auto it = sharedDirectoryWatches().find(path);
	return it != sharedDirectoryWatches().end() ? it->second.lock() : nullptr;
}

// Deleted from the event loop: the last reference can drop in a slot connected to the watch's own notifier.
// Never deleted when released after the main event loop stops, per deleteLater(): the process is exiting by then.
[[nodiscard]] std::shared_ptr<DirectoryWatch> makeDirectoryWatch(thin_io::directory_watcher watcher, std::shared_ptr<const std::atomic<bool>> abortWalks,
	QStringList excludedDirectories)
{
	return { new DirectoryWatch{ std::move(watcher), std::move(abortWalks), std::move(excludedDirectories) },
		[](DirectoryWatch* watch) { watch->deleteLater(); } };
}

// The answer of an arm
struct ArmResult
{
	// Declared before the watcher, so destroyed after it: the watcher reads it
	std::shared_ptr<std::atomic<bool>> abortWalks;
	thin_io::filesystem_result<thin_io::directory_watcher> watcher;
};

} // namespace

ChangeSubscription::ChangeSubscription(RepositoryWatcher& watcher, bool workingTree, bool stateDirectory) :
	_watcher{ &watcher },
	_workingTree{ workingTree },
	_stateDirectory{ stateDirectory }
{
}

ChangeSubscription::~ChangeSubscription()
{
	if (_watcher)
		_watcher->unsubscribe(this);
}

bool ChangeSubscription::trusted() const
{
	const RepositoryWatcher* const watcher = _watcher;
	return watcher && watcher->_trusted;
}

void ChangeSubscription::rearmIfStopped()
{
	if (_watcher)
		_watcher->rearmIfStopped();
}

DirectoryWatch::DirectoryWatch(thin_io::directory_watcher watcher, std::shared_ptr<const std::atomic<bool>> abortWalks, QStringList excludedDirectories) :
	_abortWalks{ std::move(abortWalks) },
	_watcher{ std::move(watcher) },
	_excludedDirectories{ std::move(excludedDirectories) }
{
#ifdef Q_OS_WIN
	_notifier = std::make_unique<QWinEventNotifier>(_watcher.wait_handle());
	connect(_notifier.get(), &QWinEventNotifier::activated, this, &DirectoryWatch::readEvents);
#else
	_notifier = std::make_unique<QSocketNotifier>(_watcher.wait_handle(), QSocketNotifier::Read);
	connect(_notifier.get(), &QSocketNotifier::activated, this, &DirectoryWatch::readEvents);
#endif
}

DirectoryWatch::~DirectoryWatch() = default;

bool DirectoryWatch::partialCoverage() const
{
	return _watcher.coverage() == thin_io::watch_coverage::partial;
}

QStringList DirectoryWatch::setExcludedDirectories(const QStringList& relativePaths)
{
	if (relativePaths == _excludedDirectories)
		return {};

	QStringList noLongerExcluded = std::exchange(_excludedDirectories, relativePaths);
	_watcher.set_excluded_directories(nativeStrings(relativePaths));

	const QSet<QString> excluded{ relativePaths.begin(), relativePaths.end() };
	noLongerExcluded.removeIf([&excluded](const QString& path) { return excluded.contains(path); });
	return noLongerExcluded;
}

void DirectoryWatch::readEvents()
{
	auto events = _watcher.read_events();
	if (!events)
	{
		// Nothing drains the handle any more
		_notifier->setEnabled(false);
		emit eventsRead({ thin_io::watch_event{ .kind = thin_io::watch_event_kind::stopped, .reason = thin_io::stop_reason::failed,
			.error = events.error() } });
		return;
	}
	if (!events->empty())
		emit eventsRead(*events);
}

RepositoryWatcher::RepositoryWatcher(Repository& repository) :
	_repository{ repository }
{
	connect(&_repository, &Repository::refreshed, this, &RepositoryWatcher::applyExclusions);
}

RepositoryWatcher::~RepositoryWatcher()
{
	abortPendingArms();
}

std::unique_ptr<ChangeSubscription> RepositoryWatcher::subscribe(bool workingTree, bool stateDirectory)
{
	assert_r(workingTree || stateDirectory);

	std::unique_ptr<ChangeSubscription> subscription{ new ChangeSubscription{ *this, workingTree, stateDirectory } };
	_subscriptions.push_back(subscription.get());
	if (busy())
		_armAgain = true;
	else
		updateWatches(); // the tree, for the first subscription wanting it; ready() for this one in any case
	return subscription;
}

void RepositoryWatcher::readPendingChanges()
{
	// A copy: a stop releases its watch
	std::vector<std::shared_ptr<DirectoryWatch>> watches;
	for (const Watch& watch : _watches)
		watches.push_back(watch.watch);
	for (const std::shared_ptr<DirectoryWatch>& watch : watches)
		watch->readEvents();
}

void RepositoryWatcher::unsubscribe(const ChangeSubscription* subscription)
{
	std::erase(_subscriptions, subscription);
	if (!_subscriptions.empty())
	{
		// The state directories in the tree are armed before the tree watch goes
		if (busy())
		{
			abortArmsNotNeeded();
			_armAgain = true;
		}
		else
			updateWatches();
		return;
	}

	// The roots are queried again by the next first subscription: they may have moved
	++_generation;
	_rootsQuery.cancel();
	_rootsQueryRunning = false;
	_roots.reset();
	abortPendingArms();
	_armAgain = _rootsMissing = _trusted = false;
	while (!_watches.empty())
		releaseWatchAt(_watches.size() - 1);
}

void RepositoryWatcher::rearmIfStopped()
{
	if (_rootsMissing && !busy())
		queryRoots();
}

void RepositoryWatcher::updateWatches()
{
	// Another repository may be where a root was, with other state directories
	if (!_roots || _rootsMissing)
		queryRoots();
	else
		armNeededRoots();
}

void RepositoryWatcher::queryChangedRoots()
{
	_rootsMissing = true;
	if (busy())
		_armAgain = true;
	else
		queryRoots();
}

void RepositoryWatcher::queryRoots()
{
	_rootsQueryRunning = true;
	// Checked: a backend may answer without a process to cancel
	_rootsQuery = _repository.watchedRoots(this, [this, generation = _generation](std::expected<std::vector<WatchedRoot>, QString> roots) {
		if (generation != _generation)
			return;

		_rootsQueryRunning = false;
		if (roots)
		{
			_roots = std::move(*roots);
			// One of them may be in a directory excluded until now. A change dropped there is reported as the arming ends: the
			// roots are queried only at the start and after changes may have been missed.
			for (const Watch& watch : _watches)
				(void)watch.watch->setExcludedDirectories(exclusionsUnder(watch.root));
		}
		else
			_roots.reset(); // untrusted: rearmIfStopped() queries again
		armNeededRoots();
	});
}

std::vector<WatchedRoot> RepositoryWatcher::neededRoots() const
{
	if (!_roots)
		return {};

	const bool workingTree = std::ranges::any_of(_subscriptions, &ChangeSubscription::_workingTree);
	const auto treeWatchCovers = [this](const WatchedRoot& covered) {
		return std::ranges::any_of(*_roots, [&covered](const WatchedRoot& root) {
			return root != covered && root.scope == ChangeScope::WorkingTree && root.recursive && relativePathWithin(root.path, covered.path).has_value();
		});
	};

	std::vector<WatchedRoot> needed;
	for (const WatchedRoot& root : *_roots)
	{
		const bool isWanted = root.scope == ChangeScope::StateDirectory || workingTree;
		if (isWanted && !(workingTree && treeWatchCovers(root)))
			needed.push_back(root);
	}
	return needed;
}

void RepositoryWatcher::armNeededRoots()
{
	assert_r(!busy());

	for (const WatchedRoot& root : neededRoots())
	{
		if (!isWatched(root))
			armRoot(root);
	}
	if (_pendingArms.empty())
		finishArming();
}

void RepositoryWatcher::armRoot(const WatchedRoot& root)
{
	if (!root.recursive)
	{
		if (std::shared_ptr<DirectoryWatch> shared = sharedDirectoryWatch(root.path))
		{
			adoptWatch(root, std::move(shared));
			return;
		}
	}

	auto abortWalks = std::make_shared<std::atomic<bool>>(false);
	_pendingArms.push_back({ root, abortWalks });
	QStringList exclusions = exclusionsUnder(root);
	thin_io::watch_options options{ .recursive = root.recursive, .excluded_directories = nativeStrings(exclusions), .abort_walks = abortWalks.get() };
	// Answered through the application object, which outlives this watcher, and only applied while this one lives
	QThreadPool::globalInstance()->start([guard = QPointer<RepositoryWatcher>{ this }, generation = _generation, root, exclusions = std::move(exclusions),
		nativeRoot = nativeString(root.path), options = std::move(options), abortWalks = std::move(abortWalks)]() mutable {
		// Shared: a functor posted to an event loop must be copyable
		auto armed = std::make_shared<ArmResult>(ArmResult{ abortWalks, thin_io::directory_watcher::watch(nativeRoot.c_str(), std::move(options)) });
		QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, generation, root, exclusions, armed] {
			if (!guard || generation != guard->_generation)
				return;

			std::erase_if(guard->_pendingArms, [&armed](const PendingArm& arm) { return arm.abortWalks == armed->abortWalks; });
			// Never adopted once aborted, even with complete coverage: abort_walks stays set, so the watcher would skip its later walks too
			// armNeededRoots() arms the root again if it is still needed
			if (armed->watcher && !*armed->abortWalks)
			{
				std::shared_ptr<DirectoryWatch> watch;
				if (!root.recursive)
					watch = sharedDirectoryWatch(root.path); // armed meanwhile by another repository
				if (!watch)
				{
					watch = makeDirectoryWatch(std::move(*armed->watcher), armed->abortWalks, exclusions);
					if (!root.recursive)
						sharedDirectoryWatches()[root.path] = watch;
				}
				guard->adoptWatch(root, std::move(watch));
			}
			if (guard->_pendingArms.empty())
				guard->finishArming();
		}, Qt::QueuedConnection);
	});
}

void RepositoryWatcher::adoptWatch(const WatchedRoot& root, std::shared_ptr<DirectoryWatch> watch)
{
	// A refresh may have replaced them while the watch was being set up
	if (root.recursive)
		(void)watch->setExcludedDirectories(exclusionsUnder(root));
	connect(watch.get(), &DirectoryWatch::eventsRead, this, [this, root](const std::vector<thin_io::watch_event>& events) { onEvents(root, events); });
	_watches.push_back({ root, std::move(watch) });
}

void RepositoryWatcher::finishArming()
{
	if (std::exchange(_armAgain, false))
	{
		updateWatches();
		return;
	}

	const std::vector<WatchedRoot> needed = neededRoots();
	const bool rootsMissing = !_roots || !std::ranges::all_of(needed, [this](const WatchedRoot& root) { return isWatched(root); });
	// Only once every needed root is watched: until then, a watch no longer needed may be the only one covering a part of a missing root
	ChangedScopes changed;
	if (!rootsMissing)
		changed = releaseWatchesExcept(needed);
	if (std::exchange(_rootsMissing, rootsMissing) && !rootsMissing)
		changed.workingTree = changed.stateDirectory = true; // what happened while a root was not watched is unknown
	if (changed.roots)
		queryChangedRoots();

	// Listed before any signal: a slot may subscribe, and the new subscription's own arming makes it ready
	const Subscriptions subscriptions = guardedSubscriptions();
	for (const QPointer<ChangeSubscription>& guarded : subscriptions)
	{
		ChangeSubscription* const subscription = guarded;
		if (std::exchange(subscription->_readyQueued, true))
			continue;
		// Never before subscribeToChanges() returns: the caller connects to it afterwards
		QMetaObject::invokeMethod(subscription, [subscription] {
			subscription->_ready = true;
			emit subscription->ready();
		}, Qt::QueuedConnection);
	}

	updateTrust();
	// No member access from here on: a slot may have destroyed the repository
	reportChanged(subscriptions, changed);
}

void RepositoryWatcher::abortPendingArms()
{
	for (const PendingArm& arm : _pendingArms)
		*arm.abortWalks = true;
	_pendingArms.clear();
}

void RepositoryWatcher::abortArmsNotNeeded()
{
	const std::vector<WatchedRoot> needed = neededRoots();
	for (const PendingArm& arm : _pendingArms)
	{
		if (std::ranges::find(needed, arm.root) == needed.end())
			*arm.abortWalks = true;
	}
}

RepositoryWatcher::Subscriptions RepositoryWatcher::guardedSubscriptions() const
{
	return { _subscriptions.begin(), _subscriptions.end() };
}

bool RepositoryWatcher::isWatched(const WatchedRoot& root) const
{
	return std::ranges::find(_watches, root, &Watch::root) != _watches.end();
}

RepositoryWatcher::ChangedScopes RepositoryWatcher::releaseWatchesExcept(const std::vector<WatchedRoot>& needed)
{
	ChangedScopes unread;
	for (size_t i = _watches.size(); i-- > 0;)
	{
		const Watch released = _watches[i];
		if (std::ranges::find(needed, released.root) != needed.end())
			continue;

		releaseWatchAt(i);
		// A change made before the replacing watch was set up is reported by this one alone. A non-recursive watch has no replacement.
		if (released.root.recursive)
		{
			const QObject collecting; // the connection ends with it
			connect(released.watch.get(), &DirectoryWatch::eventsRead, &collecting, [&](const std::vector<thin_io::watch_event>& events) {
				const ChangedScopes scopes = changedScopes(released.root, events);
				unread.workingTree |= scopes.workingTree;
				unread.stateDirectory |= scopes.stateDirectory;
				unread.roots |= scopes.roots;
			});
			released.watch->readEvents();
		}
	}
	return unread;
}

void RepositoryWatcher::releaseWatchAt(size_t index)
{
	assert_and_return_r(index < _watches.size(), );

	disconnect(_watches[index].watch.get(), nullptr, this, nullptr);
	_watches.erase(_watches.begin() + static_cast<ptrdiff_t>(index));
}

RepositoryWatcher::ChangedScopes RepositoryWatcher::changedScopes(const WatchedRoot& root, const std::vector<thin_io::watch_event>& events) const
{
	ChangedScopes scopes;
	const auto classify = [&](const thin_io::native_string& nativePath) {
		const QString path = changedPath(nativePath);
		if (const std::optional<ChangeScope> scope = _repository.changeScope(root, path))
			(*scope == ChangeScope::WorkingTree ? scopes.workingTree : scopes.stateDirectory) = true;
		scopes.roots = scopes.roots || _repository.mayChangeWatchedRoots(root, path);
	};
	for (const thin_io::watch_event& event : events)
	{
		switch (event.kind)
		{
		case thin_io::watch_event_kind::modified:
			// Windows reports a directory as modified when an entry in it comes or goes. The entry has its own event, which may be noise.
			if (event.entry != thin_io::entry_kind::directory)
				classify(event.path);
			break;
		case thin_io::watch_event_kind::overflow:
		case thin_io::watch_event_kind::stopped: // the changes after it go unreported
			scopes.workingTree = scopes.stateDirectory = scopes.roots = true;
			break;
		case thin_io::watch_event_kind::renamed:
			classify(event.old_path);
			classify(event.path);
			break;
		default:
			classify(event.path);
			break;
		}
	}
	return scopes;
}

void RepositoryWatcher::onEvents(const WatchedRoot& root, const std::vector<thin_io::watch_event>& events)
{
	const ChangedScopes changed = changedScopes(root, events);
	const bool stopped = std::ranges::find(events, thin_io::watch_event_kind::stopped, &thin_io::watch_event::kind) != events.end();
	if (stopped)
	{
		const auto it = std::ranges::find(_watches, root, &Watch::root);
		if (it != _watches.end())
			releaseWatchAt(static_cast<size_t>(it - _watches.begin()));
		// Before any signal: a slot may subscribe to another repository, which would adopt the stopped watch while a third one still holds it
		if (!root.recursive)
			sharedDirectoryWatches().erase(root.path);
		_rootsMissing = true;
	}
	// After a stop rearmIfStopped() queries the roots. Not after the stop of a watch being replaced: finishArming() would not find
	// its root missing, though a git directory may have moved out before the tree's watch was set up.
	const auto isNeeded = [this, &root] {
		const std::vector<WatchedRoot> needed = neededRoots();
		return std::ranges::find(needed, root) != needed.end();
	};
	const bool queryAgain = changed.roots && (!stopped || (busy() && !isNeeded()));
	if (queryAgain)
		queryChangedRoots();

	const Subscriptions subscriptions = guardedSubscriptions();
	// Without a stop too: a directory that appeared may be one that cannot be watched. An arming under way updates the trust as it ends.
	if (stopped || queryAgain || !busy())
		updateTrust();
	// No member access from here on: a slot may have destroyed the repository
	reportChanged(subscriptions, changed);
}

void RepositoryWatcher::reportChanged(const Subscriptions& subscriptions, ChangedScopes scopes)
{
	for (const QPointer<ChangeSubscription>& guarded : subscriptions)
	{
		ChangeSubscription* const subscription = guarded;
		if (subscription && subscription->_ready
			&& ((scopes.workingTree && subscription->_workingTree) || (scopes.stateDirectory && subscription->_stateDirectory)))
			emit subscription->changed();
	}
}

void RepositoryWatcher::applyExclusions()
{
	// The watch dropped the changes made in a directory between the refresh reading it and the exclusion ending here
	bool changesDropped = false;
	for (const Watch& watch : _watches)
	{
		if (!watch.root.recursive)
			continue;
		const QStringList noLongerExcluded = watch.watch->setExcludedDirectories(exclusionsUnder(watch.root));
		if (watch.root.scope == ChangeScope::WorkingTree)
		{
			const QDir root{ watch.root.path };
			changesDropped |= std::ranges::any_of(noLongerExcluded, [&root](const QString& directory) { return root.exists(directory); });
		}
	}

	const Subscriptions subscriptions = guardedSubscriptions();
	if (!busy())
		updateTrust(); // a directory no longer excluded may be one that cannot be watched
	// No member access from here on: a slot may have destroyed the repository
	reportChanged(subscriptions, { .workingTree = changesDropped });
}

QStringList RepositoryWatcher::exclusionsUnder(const WatchedRoot& root) const
{
	QStringList exclusions;
	if (!root.recursive)
		return exclusions;

	// The roots this one covers: a directory ignored as a whole can hold one, such as the git directory or the global excludes file's
	QStringList coveredRoots;
	if (_roots)
	{
		for (const WatchedRoot& other : *_roots)
		{
			if (const std::optional<QString> relative = relativePathWithin(root.path, other.path); relative && !relative->isEmpty())
				coveredRoots.push_back(*relative + QLatin1Char('/'));
		}
	}

	for (const QString& directory : _repository.unwatchedDirectories())
	{
		const std::optional<QString> relative = relativePathWithin(root.path, directory);
		if (!relative || relative->isEmpty())
			continue;
		// Case-insensitive: a directory watched needlessly costs less than a missed change
		const bool holdsRoot = std::ranges::any_of(coveredRoots, [prefix = *relative + QLatin1Char('/')](const QString& covered) {
			return covered.startsWith(prefix, Qt::CaseInsensitive);
		});
		if (!holdsRoot)
			exclusions.push_back(*relative);
	}
	return exclusions;
}

void RepositoryWatcher::updateTrust()
{
	const bool trusted = !_rootsMissing && std::ranges::none_of(_watches, [](const Watch& watch) { return watch.watch->partialCoverage(); });
	if (trusted == std::exchange(_trusted, trusted))
		return;

	for (const QPointer<ChangeSubscription>& guarded : guardedSubscriptions())
	{
		ChangeSubscription* const subscription = guarded;
		if (!subscription || !subscription->_ready)
			continue; // one not ready reads trusted() at ready()
		if (subscription->trusted() != trusted)
			continue; // a slot changed the trust again, which has been signalled
		if (trusted)
			emit subscription->trustRestored();
		else
			emit subscription->trustLost();
	}
}

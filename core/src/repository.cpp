#include "repository.h"
#include "repositorywatcher.h"

#include "assert/advanced_assert.h"
#include "fs.hpp" // thin_io

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

namespace {

// The filesystem's own identity for one directory, absent where the path is gone or its filesystem exposes
// none. thin_io opens the handle with FILE_FLAG_BACKUP_SEMANTICS, so a directory answers as a file does.
// link_behavior::follow: a junction must answer as the directory it points at, not as the reparse point.
std::optional<thin_io::entry_identity> directoryIdentity(const QString& path)
{
#ifdef Q_OS_WIN
	const std::wstring native = path.toStdWString();
	const auto metadata = thin_io::get_entry_metadata(native.c_str(), thin_io::link_behavior::follow);
#else
	const QByteArray native = QFile::encodeName(path);
	const auto metadata = thin_io::get_entry_metadata(native.constData(), thin_io::link_behavior::follow);
#endif
	if (!metadata)
		return {};
	return metadata->identity;
}

} // namespace

QString backslashEscaped(const QString& text, QStringView metacharacters)
{
	QString escaped;
	escaped.reserve(text.size() * 2);
	for (const QChar c : text)
	{
		if (metacharacters.contains(c))
			escaped += QLatin1Char('\\');
		escaped += c;
	}
	return escaped;
}

QString escapedForRegex(const QString& literal)
{
	return backslashEscaped(literal, u".^$*+?()[]{}|\\");
}

bool sameRepositoryPath(const QString& left, const QString& right)
{
	return left.compare(right, Qt::CaseInsensitive) == 0;
}

bool sameDirectoryOnDisk(const QString& left, const QString& right)
{
	if (sameRepositoryPath(left, right))
		return true; // identical spellings need no handle opened

	const std::optional<thin_io::entry_identity> leftIdentity = directoryIdentity(left);
	return leftIdentity && leftIdentity == directoryIdentity(right);
}

SubmoduleDiscardPlan discardPlanFor(const std::vector<CommitFileChange>& changes, bool nestedSubmoduleChanged)
{
	if (nestedSubmoduleChanged)
		return { .refusal = QObject::tr("It has a submodule of its own that is uncommitted or has moved. Open it and discard there.") };

	SubmoduleDiscardPlan plan;
	for (const CommitFileChange& change : changes)
	{
		if (change.type == ChangeType::Untracked)
			continue; // not in version control: nothing to restore, nothing to take out of it
		if (change.type == ChangeType::Added)
		{
			plan.keptOnDisk.push_back(change.path);
			continue;
		}

		plan.restored.push_back(change.oldPath.isEmpty() ? change.path : change.oldPath);
		if (!change.oldPath.isEmpty())
			plan.keptOnDisk.push_back(change.path); // a rename's new name is in no commit
	}

	if (plan.restored.isEmpty() && plan.keptOnDisk.isEmpty())
		return { .refusal = QObject::tr("What is uncommitted there is inside a submodule of its own. Open it and discard there.") };
	return plan;
}

Repository::Repository(QString rootPath, QObject* parent) :
	QObject(parent),
	_rootPath{ std::move(rootPath) }
{
}

Repository::~Repository() = default;

std::unique_ptr<ChangeSubscription> Repository::subscribeToChanges(std::initializer_list<ChangeScope> scopes)
{
	if (!_watcher)
		_watcher = std::make_unique<RepositoryWatcher>(*this);
	return _watcher->subscribe(std::ranges::find(scopes, ChangeScope::WorkingTree) != scopes.end(),
		std::ranges::find(scopes, ChangeScope::StateDirectory) != scopes.end());
}

std::optional<QString> relativePathWithin(const QString& root, const QString& path)
{
	// Another drive's path comes back absolute
	const QString relative = QDir{ root }.relativeFilePath(path);
	if (relative == QLatin1String("."))
		return QString{};
	if (QDir::isAbsolutePath(relative) || relative == QLatin1String("..") || relative.startsWith(QLatin1String("../")))
		return std::nullopt;
	return relative;
}

std::optional<QString> relativePathOnDisk(const QString& root, const QString& path)
{
	if (std::optional<QString> relative = relativePathWithin(root, path))
		return relative;
	if (sameDirectoryOnDisk(path, root))
		return QString{};

	QFileInfo entry{ QDir::cleanPath(path) };
	QStringList below;
	for (;;)
	{
		below.prepend(entry.fileName());
		const QString parent = entry.absolutePath();
		if (sameDirectoryOnDisk(parent, root))
			return below.join(QLatin1Char('/'));
		if (QDir{ parent }.isRoot())
			return std::nullopt;
		entry = QFileInfo{ parent };
	}
}

QString repositoryDisplayName(const QString& root)
{
	const QString name = QFileInfo{ root }.fileName();
	return name.isEmpty() ? QDir::toNativeSeparators(root) : name; // a drive root has no directory name
}

QString Repository::name() const
{
	return repositoryDisplayName(_rootPath);
}

void Repository::refresh(std::function<void()> onDone)
{
	if (_refreshing)
	{
		_refreshPending = true;
		if (onDone)
			_pendingRefreshCallbacks.push_back(std::move(onDone));
		return;
	}

	_refreshing = true;
	_runningRefreshCallbacks = std::exchange(_pendingRefreshCallbacks, {});
	if (onDone)
		_runningRefreshCallbacks.push_back(std::move(onDone));
	// The changes already queued are reported first: the windows' pending refreshes are this run, which reads them
	if (_watcher)
	{
		const QPointer<Repository> self{ this };
		_watcher->readPendingChanges();
		if (!self)
			return; // destroyed by a slot connected to a subscription
	}
	emit refreshStarted();
	startRefresh();
}

void Repository::completeRefresh(RepoState state, std::vector<FileEntry> files)
{
	if (state.known())
	{
		_state = std::move(state);
		_files = std::move(files);
		++_refreshGeneration;
	}
	else
		_state.readFailure = std::move(state.readFailure); // the rest stays from the last successful run

	_refreshing = false;
	// Taken before any slot or callback runs: one that starts a refresh fills the list for its own run
	const std::vector<std::function<void()>> completedRunCallbacks = std::exchange(_runningRefreshCallbacks, {});
	const QPointer<Repository> self{ this };
	emit refreshed(); // the subscriptions signal in it, and a slot connected to one may destroy this repository

	if (self && _refreshPending)
	{
		_refreshPending = false;
		refresh();
	}
	if (!self)
		return;

	for (const std::function<void()>& callback : completedRunCallbacks)
		callback();
}

void Repository::runAfterCurrentRefresh(std::function<void()> fn)
{
	if (_refreshing)
		_runningRefreshCallbacks.push_back(std::move(fn));
	else
		fn();
}

Repository::StateStamp Repository::stateStamp() const
{
	return { _refreshGeneration, probeOperation(), probeHeadSha() };
}

bool Repository::stateMatches(const StateStamp& stamp) const
{
	return _refreshGeneration == stamp.refreshGeneration && probeOperation() == stamp.probedOp && probeHeadSha() == stamp.probedHeadSha;
}

void Repository::beginMutation(const QObject* holder)
{
	assert_r(holder && !_mutationHolder);
	_mutationHolder = holder;
	emit writeStateChanged();
}

void Repository::endMutation()
{
	_mutationHolder = nullptr;
	emit writeStateChanged();
}

void Repository::beginPush(const QObject* holder)
{
	assert_r(holder && !_pushHolder);
	_pushHolder = holder;
	emit writeStateChanged();
}

void Repository::endPush()
{
	_pushHolder = nullptr;
	emit writeStateChanged();
}

#pragma once

// Helpers the repository backend tests share: scratch files and processes, and waiting on asynchronous answers

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "repository.h"
#include "repositorywatcher.h"

DISABLE_COMPILER_WARNINGS
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTimer>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// How long any wait on a process or an answer lasts before the test fails
inline constexpr int TestTimeoutMs = 60'000;

// Points every later git, the backend's included, at an empty global config and away from the system one
inline void useEmptyGitConfig(const QString& configPath)
{
	REQUIRE(QFile{ configPath }.open(QIODevice::WriteOnly));
	qputenv("GIT_CONFIG_GLOBAL", configPath.toUtf8());
	qputenv("GIT_CONFIG_NOSYSTEM", "1");
}

// Creates the directories on the way
inline void writeFile(const QString& root, const QString& relativePath, const QByteArray& content)
{
	const QString path = QDir{ root }.filePath(relativePath);
	REQUIRE(QDir{}.mkpath(QFileInfo{ path }.absolutePath()));
	QFile file{ path };
	REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
	file.write(content);
}

// The exit code, -1 where the process crashed, and its stdout and stderr merged
[[nodiscard]] inline std::pair<int, QString> runProcess(const QString& program, const QStringList& arguments, const QString& workDir)
{
	QProcess process;
	process.setWorkingDirectory(workDir);
	process.setProcessChannelMode(QProcess::MergedChannels);
	process.start(program, arguments);
	REQUIRE(process.waitForFinished(TestTimeoutMs));
	return { process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1, QString::fromUtf8(process.readAll()) };
}

// `link` becomes a junction to `target` on Windows, where a symbolic link needs a privilege, and a symbolic link elsewhere
inline void linkDirectory(const QString& link, const QString& target)
{
#ifdef Q_OS_WIN
	const auto [exitCode, output] = runProcess(QStringLiteral("cmd"),
		{ QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), QDir::toNativeSeparators(link), QDir::toNativeSeparators(target) },
		QFileInfo{ link }.absolutePath());
	INFO(output.toStdString());
	REQUIRE(exitCode == 0);
#else
	REQUIRE(QFile::link(target, link));
#endif
}

// Runs one asynchronous operation to its answer: `start` hands the operation the callback
template <typename T>
[[nodiscard]] std::expected<T, QString> awaitAnswer(const std::function<void(Vcs::Answer<T>)>& start)
{
	QEventLoop loop;
	QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
	std::optional<std::expected<T, QString>> answer;
	start([&](std::expected<T, QString> result) {
		answer = std::move(result);
		loop.quit();
	});
	loop.exec();

	REQUIRE(answer.has_value()); // the timer fired instead of the operation answering
	return *std::move(answer);
}

// The answer's value; requires the operation to have succeeded
template <typename T>
T requireSuccess(std::expected<T, QString> answer)
{
	INFO((answer ? QString{} : answer.error()).toStdString());
	REQUIRE(answer.has_value());
	if constexpr (!std::is_void_v<T>)
		return *std::move(answer);
}

// Runs one planned push step to its end; requires it to succeed
inline void runPushStepToSuccess(Repository& repository, const PushStep& step)
{
	QEventLoop loop;
	QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
	std::optional<ProcessResult> result;
	repository.runPushStep(step, /*setUpstream=*/false, [&](const ProcessResult& r) {
		result = r;
		loop.quit();
	});
	loop.exec();

	REQUIRE(result.has_value()); // the timer fired instead of the step finishing
	INFO(result->errorText().toStdString());
	REQUIRE(result->ok);
}

// Requires the refresh to have read the state
inline void refreshToCompletion(Repository& repository)
{
	QEventLoop loop;
	QTimer::singleShot(TestTimeoutMs, &loop, &QEventLoop::quit);
	repository.refresh([&loop] { loop.quit(); });
	loop.exec();

	REQUIRE_FALSE(repository.refreshing());
	INFO(repository.state().readFailure.toStdString());
	REQUIRE(repository.state().known());
}

// The rows sorted by path
[[nodiscard]] inline std::pair<std::vector<FileEntry>, RepoState> refreshedRowsAndState(Repository& repository)
{
	refreshToCompletion(repository);
	std::vector<FileEntry> files = repository.files();
	std::ranges::sort(files, {}, &FileEntry::path);
	return { std::move(files), repository.state() };
}

// The subjects of the commits the walk lists, newest first; requires the walk to succeed
[[nodiscard]] inline QStringList loggedSubjects(Repository& repository, Repository::LogQuery query)
{
	query.maxCommits = 50;
	const std::vector<CommitRecord> commits = requireSuccess(awaitAnswer<std::vector<CommitRecord>>(
		[&](Vcs::Answer<std::vector<CommitRecord>> onDone) { repository.commitLog(query, &repository, std::move(onDone)); }));
	QStringList listed;
	for (const CommitRecord& commit : commits)
		listed << commit.subject();
	return listed;
}

[[nodiscard]] inline QStringList pathsOf(const std::vector<FileEntry>& files)
{
	QStringList paths;
	for (const FileEntry& file : files)
		paths.push_back(file.path);
	return paths;
}

[[nodiscard]] inline const char* nameOf(ChangeType type)
{
	switch (type)
	{
	case ChangeType::Modified: return "Modified";
	case ChangeType::Added: return "Added";
	case ChangeType::Untracked: return "Untracked";
	case ChangeType::Deleted: return "Deleted";
	case ChangeType::Renamed: return "Renamed";
	case ChangeType::TypeChanged: return "TypeChanged";
	case ChangeType::Conflicted: return "Conflicted";
	}
	return "?";
}

[[nodiscard]] inline const char* nameOf(SubmoduleContent content)
{
	switch (content)
	{
	case SubmoduleContent::Clean: return "Clean";
	case SubmoduleContent::Untracked: return "Untracked";
	case SubmoduleContent::DirtyTracked: return "DirtyTracked";
	case SubmoduleContent::Unknown: return "Unknown";
	}
	return "?";
}

[[nodiscard]] inline const char* nameOf(IgnoreScope scope)
{
	switch (scope)
	{
	case IgnoreScope::ExactPath: return "ExactPath";
	case IgnoreScope::Extension: return "Extension";
	case IgnoreScope::Name: return "Name";
	case IgnoreScope::Directory: return "Directory";
	}
	return "?";
}

// Each pattern as "<text> <scope>", in the order offered
[[nodiscard]] inline QStringList describedPatterns(const std::vector<IgnorePattern>& patterns)
{
	QStringList described;
	for (const IgnorePattern& pattern : patterns)
		described.push_back(pattern.text + QLatin1Char(' ') + QLatin1String(nameOf(pattern.scope)));
	return described;
}

// A file name ignored by its pattern of `scope`: the path that pattern must exclude, and a near miss it must leave alone
struct IgnoreCase
{
	QString name;
	IgnoreScope scope;
	QString ignoredPath;
	QString nearMiss;
};

// The ignore file `repository` writes for every case, starting from none
[[nodiscard]] inline QByteArray ignoreFileFor(const Repository& repository, const std::vector<IgnoreCase>& cases)
{
	QByteArray content;
	for (const IgnoreCase& ignoreCase : cases)
	{
		const std::vector<IgnorePattern> patterns = repository.ignorePatternsFor(ignoreCase.name, /*isDirectory=*/false);
		const auto pattern = std::ranges::find(patterns, ignoreCase.scope, &IgnorePattern::scope);
		REQUIRE(pattern != patterns.end());
		content = repository.ignoreFileWithPatternAdded(content, *pattern);
	}
	return content;
}

// `ignoredPaths`: the tool's answer, those of the paths given that its ignore files exclude, in any order
inline void checkIgnoredExactly(const std::vector<IgnoreCase>& cases, const std::function<QStringList(const QStringList&)>& ignoredPaths)
{
	QStringList ignored, nearMisses;
	for (const IgnoreCase& ignoreCase : cases)
	{
		ignored << ignoreCase.ignoredPath;
		nearMisses << ignoreCase.nearMiss;
	}
	// Sorted, and quoted so that a failure shows a trailing space or tab
	const auto quoted = [](QStringList paths) {
		paths.sort();
		return (QLatin1Char('"') + paths.join(QStringLiteral("\", \"")) + QLatin1Char('"')).toStdString();
	};
	CHECK(quoted(ignoredPaths(ignored + nearMisses)) == quoted(ignored));
}

// Runs the event loop until `object` emits `signal` or `timeoutMs` passes; true if it emitted
template <typename Object, typename Signal>
[[nodiscard]] bool waitForSignal(const Object* object, Signal signal, int timeoutMs = TestTimeoutMs)
{
	QEventLoop loop;
	bool emitted = false;
	QObject::connect(object, signal, &loop, [&] {
		emitted = true;
		loop.quit();
	});
	QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
	loop.exec();
	return emitted;
}

// How long a test waits for a change notification that must not come
inline constexpr int QuietPeriodMs = 1'500;
// The same for one that must come: below TestTimeoutMs, so that a missing one fails the test sooner
inline constexpr int NotificationTimeoutMs = 30'000;

// Lets the notifications a change already caused arrive, so that a later check sees only its own
inline void settle(const ChangeSubscription& subscription)
{
	while (waitForSignal(&subscription, &ChangeSubscription::changed, 500))
		;
}

// Whether the subscription reports a change during one refresh or shortly after it
[[nodiscard]] inline bool refreshReportsChange(Repository& repository, const ChangeSubscription& subscription)
{
	bool changed = false;
	QObject context;
	QObject::connect(&subscription, &ChangeSubscription::changed, &context, [&changed] { changed = true; });
	refreshToCompletion(repository);
	return changed || waitForSignal(&subscription, &ChangeSubscription::changed, QuietPeriodMs);
}

// Requires the query to succeed
[[nodiscard]] inline std::vector<WatchedRoot> requireWatchedRoots(Repository& repository)
{
	return requireSuccess(awaitAnswer<std::vector<WatchedRoot>>([&](Vcs::Answer<std::vector<WatchedRoot>> onDone) {
		repository.watchedRoots(&repository, std::move(onDone));
	}));
}

// The same directories in the same order, each compared by identity on disk: the tools spell a path their own way
inline void requireSameDirectories(const QStringList& actual, const QStringList& expected)
{
	INFO(actual.join(QLatin1Char('\n')).toStdString());
	REQUIRE(actual.size() == expected.size());
	for (qsizetype i = 0; i < actual.size(); ++i)
	{
		INFO(expected[i].toStdString());
		CHECK(sameDirectoryOnDisk(actual[i], expected[i]));
	}
}

// The rows, one per line, for a failed check to print: `CHECK(describedRows(files) == "")` asserts there are none
[[nodiscard]] inline std::string describedRows(const std::vector<FileEntry>& files)
{
	std::string text;
	for (const FileEntry& file : files)
	{
		text += file.path.toStdString() + ": " + nameOf(file.type);
		if (file.isSubmodule)
			text += std::string{ ", submodule, pointer " } + (file.pointerMoved ? "moved" : "unmoved") + ", content " + nameOf(file.content);
		text += '\n';
	}
	return text;
}

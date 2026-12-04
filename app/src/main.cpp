#include "commitwindow.h"
#include "hgprocess.h"
#include "historywindow.h"
#include "init_logging.h"
#include "launchrequest.h"
#include "recentrepositories.h"
#include "repositoryfactory.h"
#include "repositorywindows.h"
#include "settings.h"
#include "smoketest.h"
#include "theme.h"
#include "updatecheck.h"
#include "welcomewindow.h"

#include "appimage/appimagedesktopentry.h"
#include "assert/advanced_assert.h"
#include "dialogs/messagedialog.h"

DISABLE_COMPILER_WARNINGS
#include <QApplication>
#include <QByteArrayList>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QString>
#include <QStringList>
#include <QtGlobal> // qgetenv, qputenv
RESTORE_COMPILER_WARNINGS

#include <expected>
#include <optional>
#include <vector>

namespace {

// Ends the hg command servers, which outlive the last window: static destruction runs after QApplication is gone
int runApplication()
{
	const int exitCode = QApplication::exec();
	Hg::shutdown();
	return exitCode;
}

#ifdef Q_OS_MACOS
// launchd's PATH lacks the Homebrew and MacPorts directories: an app started from Finder or the Dock inherits it
// Both package managers' shell setup puts these first: the app then runs the same git and hg as a terminal
// A directory already on PATH is not moved: a terminal launch keeps the user's order
void prependPackageManagerDirectoriesToPath()
{
	const QByteArray inheritedPath = qgetenv("PATH");
	const QByteArrayList inheritedDirectories = inheritedPath.split(':');
	QByteArrayList path;
	for (const char* directory : { "/opt/homebrew/bin", "/usr/local/bin", "/opt/local/bin" })
	{
		if (!inheritedDirectories.contains(directory))
			path.append(directory);
	}
	if (!inheritedPath.isEmpty()) // an empty entry would put the current directory on PATH
		path.append(inheritedPath);
	qputenv("PATH", path.join(':'));
}
#endif

// The window `request` asks for, shown. Null where nothing opened, with the failure already reported.
// Relative paths are taken from `workingDirectory`, the launch's own.
QWidget* openRequestedWindow(const LaunchRequest& request, const QString& workingDirectory)
{
	assert_r(request.kind != LaunchRequest::Kind::SmokeTest);
	const QDir base{ workingDirectory };
	QStringList absolutePaths;
	for (const QString& path : request.paths)
		absolutePaths << QDir::cleanPath(base.absoluteFilePath(QDir::fromNativeSeparators(path)));

	// A repository is found from a folder, so a file is looked up from its own.
	// A history may name a file deleted since, so there any path but a folder is taken for a file; a commit window's path must exist.
	const QFileInfo first{ absolutePaths.isEmpty() ? workingDirectory : absolutePaths.front() };
	const bool firstIsFile = request.kind == LaunchRequest::Kind::History ? !first.isDir() : first.isFile();
	const QString searchedFolder = firstIsFile ? first.absolutePath() : first.absoluteFilePath();
	if (request.kind == LaunchRequest::Kind::Commit)
		return openRepositoryWindowAt(searchedFolder, nullptr);

	const std::optional<RepositoryLocation> location = findRepositoryAt(searchedFolder, nullptr);
	if (!location)
		return nullptr;

	bool wholeRepository = absolutePaths.isEmpty();
	QStringList repoRelativePaths;
	for (const QString& path : absolutePaths)
	{
		const std::optional<QString> relative = relativePathOnDisk(location->root, path);
		if (!relative)
		{
			MessageDialog::notice(nullptr, QApplication::applicationName(), QObject::tr("'%1' is not inside the repository at '%2'.")
				.arg(QDir::toNativeSeparators(path), QDir::toNativeSeparators(location->root)), {}, QMessageBox::Critical);
			return nullptr;
		}
		wholeRepository |= relative->isEmpty(); // the root narrows nothing
		repoRelativePaths << *relative;
	}
	if (wholeRepository)
		return showRepositoryHistory(*location);

	auto* window = new HistoryWindow(*location, repoRelativePaths);
	window->show();
	return window;
}

// The first window, shown. Null when an explicit path holds no repository, with the failure already reported.
QWidget* openStartupWindow(const LaunchRequest& request)
{
	// No fallback for an explicit request: used as a command line tool, the app fails like one
	if (request.kind != LaunchRequest::Kind::Commit || !request.paths.isEmpty())
		return openRequestedWindow(request, QDir::currentPath());

	// The current directory is only the first guess: started from a shortcut it is wherever that pointed,
	// and the last repository worked on is the better guess then
	if (const std::expected<RepositoryLocation, std::vector<ProcessResult>> location = findRepository(QDir::currentPath()))
		return openRepositoryWindow(*location);

	// The welcome screen also stands in where the repository to reopen is gone: a deleted folder, a drive not mounted yet
	const std::vector<RecentRepository> recent = RecentRepositories::list();
	if (Settings::startsWithLastRepository() && !recent.empty())
	{
		if (CommitWindow* window = openRecentRepository(recent.front().root, nullptr))
			return window;
	}

	return showWelcomeWindow();
}

} // namespace

// On Windows the application is a DLL that the launcher exe loads and calls into, see doc/BUILD.md
#ifdef Q_OS_WIN
extern "C" __declspec(dllexport) int ggMain(int argc, char* argv[], const wchar_t* libraryDirectory)
#else
int main(int argc, char* argv[])
#endif
{
	const ScopedApplicationLog applicationLogScope; // first: QApplication logs from its constructor to its destructor
#ifdef Q_OS_WIN
	// The Qt plugins deploy beside this dll. The default library paths name the exe's directory and the Qt prefix.
	QApplication::addLibraryPath(QString::fromWCharArray(libraryDirectory));
#endif
#ifdef Q_OS_MACOS
	prependPackageManagerDirectoriesToPath();
#endif
	QApplication app{ argc, argv };
	QApplication::setOrganizationName(QStringLiteral("GoodGit"));
	QApplication::setApplicationName(QStringLiteral("GoodGit"));
	// The name of app/res/goodgit.desktop: the AppImage desktop entry is installed from it, and Wayland matches windows to the entry by it
	QApplication::setDesktopFileName(QStringLiteral("goodgit"));
	QApplication::setWindowIcon(QIcon{ QStringLiteral(":/goodgit.svg") });

	// Not argv, which on Windows arrives in the local codepage and mangles anything outside it
	const std::expected<LaunchRequest, QString> request = parseLaunchArguments(QApplication::arguments().mid(1));
	if (request && request->kind == LaunchRequest::Kind::SmokeTest)
		return startSmokeTest(app, request->paths.front()) ? runApplication() : 1;

	applyTheme(app);
	if (!request)
	{
		MessageDialog::notice(nullptr, QApplication::applicationName(), request.error(), launchUsage(), QMessageBox::Critical);
		return 1;
	}
	checkForUpdatesIfDue();   // not in a window constructor: one window per repository would mean one check per window

	QWidget* startupWindow = openStartupWindow(*request);
	if (!startupWindow)
		return 1;

	AppImageDesktopEntry::offerOnce(startupWindow);
	return runApplication();
}

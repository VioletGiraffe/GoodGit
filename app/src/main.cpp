#include "commitwindow.h"
#include "hgprocess.h"
#include "historywindow.h"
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
#include "logger/scopedapplicationlog.h"
#include "widgets/widgetutils.h"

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

#ifdef Q_OS_WIN
#include "system/primaryinstancechannel.hpp"

DISABLE_COMPILER_WARNINGS
#include <QCryptographicHash>
RESTORE_COMPILER_WARNINGS

#include <shellapi.h> // CommandLineToArgvW

#pragma comment(lib, "shell32.lib")
#else
#include "system/processfilepath.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string_view>
#include <system_error>
#endif

#ifdef Q_OS_MACOS
#include "finderservices_mac.h"
#endif

#include <chrono>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace {

#ifndef Q_OS_WIN
constexpr std::string_view TerminalUiOption{ "--tui" };

// True for --tui, and where a window would not show on the user's screen. An explicit QT_QPA_PLATFORM needs no display.
// The Linux AppImage's AppRun makes the same choice first: this executable needs the system's X11 and GL libraries to load.
bool terminalUiRequested(int argc, char* argv[])
{
	if (std::any_of(argv + 1, argv + argc, [](const char* argument) { return argument == TerminalUiOption; }))
		return true;
	if (!qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
		return false;

#ifdef Q_OS_MACOS
	return !qEnvironmentVariableIsEmpty("SSH_CONNECTION"); // over SSH a window would open on the Mac's own screen
#else
	return qEnvironmentVariableIsEmpty("DISPLAY") && qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY");
#endif
}

// Replaces this process with ggterm, which keeps its terminal and takes its arguments except --tui.
// Returns only on failure, with this program's exit code.
int runTerminalUi(int argc, char* argv[])
{
	// Beside this executable, not beside the gg link on PATH that may have started it
	std::error_code error;
	const std::filesystem::path executable = std::filesystem::canonical(processFilePath(), error);
	if (error) // the path is empty then: a bare "ggterm" would start whatever has that name in the working directory
	{
		std::fprintf(stderr, "Could not locate ggterm: %s\n", error.message().c_str());
		return 1;
	}
	const std::filesystem::path terminalUi = executable.parent_path() / "ggterm";

	std::vector<char*> arguments{ const_cast<char*>(terminalUi.c_str()) };
	std::copy_if(argv + 1, argv + argc, std::back_inserter(arguments), [](const char* argument) { return argument != TerminalUiOption; });
	arguments.push_back(nullptr);
	::execv(terminalUi.c_str(), arguments.data());

	std::fprintf(stderr, "Could not start %s: %s\n", terminalUi.c_str(), std::strerror(errno));
	return 1;
}
#endif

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
	WidgetUtils::bringWindowToFront(window); // activated, not only shown: see openRepositoryWindow()
	return window;
}

// The window a launch opens first, shown: this process's own launch, or one forwarded to it as the primary instance.
// Null when an explicit path holds no repository, with the failure already reported.
QWidget* openLaunchWindow(const LaunchRequest& request, const QString& workingDirectory)
{
	// No fallback for an explicit request: used as a command line tool, the app fails like one
	if (request.kind != LaunchRequest::Kind::Commit || !request.paths.isEmpty())
		return openRequestedWindow(request, workingDirectory);

	// The working directory is only the first guess: started from a shortcut it is wherever that pointed,
	// and the last repository worked on is the better guess then
	if (const std::expected<RepositoryLocation, std::vector<ProcessResult>> location = findRepository(workingDirectory))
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

#ifdef Q_OS_WIN
// A launch waits this long for a primary instance still starting, then opens its windows itself
constexpr std::chrono::seconds PrimaryStartupTimeout{ 10 };

// One primary per installation, so a development build beside an installed one runs on its own.
// Lowercased: one directory reached through two spellings of its case is one installation.
std::wstring instanceChannelKey(const wchar_t* libraryDirectory)
{
	const QByteArray directory = QString::fromWCharArray(libraryDirectory).toLower().toUtf8();
	return L"GoodGit-" + QString::fromLatin1(QCryptographicHash::hash(directory, QCryptographicHash::Sha256).toHex().left(16)).toStdWString();
}

// The arguments after the program name, split by CommandLineToArgvW(). Not argv, which arrives in the local codepage
// and mangles anything outside it.
// Unlike QApplication::arguments(), these still hold the Qt options QApplication takes out, such as -style.
QStringList commandLineArguments()
{
	int count = 0;
	wchar_t** const arguments = CommandLineToArgvW(GetCommandLineW(), &count);
	assert_and_return_r(arguments, {});

	QStringList list;
	for (int i = 1; i < count; ++i)
		list << QString::fromWCharArray(arguments[i]);
	LocalFree(arguments);
	return list;
}

// Opens a launch forwarded to this primary instance as that launch would have opened it
void openForwardedLaunch(const std::vector<std::byte>& message)
{
	const std::optional<ForwardedLaunch> launch = decodedForwardedLaunch(QByteArrayView{ message.data(), qsizetype(message.size()) });
	assert_and_return_r(launch, );

	// The launch parsed itself before forwarding, but a newer gg may use an option this running one lacks
	const std::expected<LaunchRequest, QString> request = parseLaunchArguments(launch->arguments);
	if (!request)
	{
		MessageDialog::notice(nullptr, QApplication::applicationName(), request.error(), launchUsage(), QMessageBox::Critical);
		return;
	}
	openLaunchWindow(*request, launch->workingDirectory);
}
#endif

} // namespace

// On Windows the application is a DLL that the launcher exe loads and calls into, see doc/BUILD.md
#ifdef Q_OS_WIN
extern "C" __declspec(dllexport) int ggMain(int argc, char* argv[], const wchar_t* libraryDirectory)
#else
int main(int argc, char* argv[])
#endif
{
#ifndef Q_OS_WIN
	if (terminalUiRequested(argc, argv))
		return runTerminalUi(argc, argv);
#endif

	const ScopedApplicationLog applicationLogScope; // first: QApplication logs from its constructor to its destructor
#ifdef Q_OS_WIN
	// Before QApplication: a launch handed to the primary instance initializes no Qt.
	// The smoke test and a command line that does not parse run on their own, a Qt option such as -style among them.
	std::optional<PrimaryInstanceChannel> instanceChannel;
	const QStringList arguments = commandLineArguments();
	if (const auto forwarded = parseLaunchArguments(arguments); forwarded && forwarded->kind != LaunchRequest::Kind::SmokeTest)
	{
		const std::wstring channelKey = instanceChannelKey(libraryDirectory);
		instanceChannel.emplace(channelKey);
		if (!instanceChannel->isPrimary())
		{
			const QByteArray message = encodedForwardedLaunch({ .workingDirectory = QDir::currentPath(), .arguments = arguments });
			if (instanceChannel->sendToPrimary(std::as_bytes(std::span{ message }), PrimaryStartupTimeout))
				return 0;
			instanceChannel.emplace(channelKey); // the primary may have exited while this launch waited for it
		}
	}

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
#ifdef Q_OS_MACOS
	// Before any event loop runs, a startup dialog's included, so the provider is registered before AppKit finishes launching.
	// A launch without arguments opens its own window first, then the service's.
	provideFinderServices([](const LaunchRequest& serviceRequest) { openLaunchWindow(serviceRequest, QDir::currentPath()); });
#endif
	checkForUpdatesIfDue();   // not in a window constructor: one window per repository would mean one check per window

	QWidget* startupWindow = openLaunchWindow(*request, QDir::currentPath());
	if (!startupWindow)
		return 1;

#ifdef Q_OS_WIN
	// Not before the first window: a launch failing to open one exits, and the windows forwarded to it would close with it
	if (instanceChannel && instanceChannel->isPrimary())
	{
		instanceChannel->receiveMessages(openForwardedLaunch);
		// Released with the event loop: Hg::shutdown() then waits without pumping messages, and a launch would wait on it
		QObject::connect(&app, &QCoreApplication::aboutToQuit, [&instanceChannel] { instanceChannel.reset(); });
	}
#endif
	AppImageDesktopEntry::offerOnce(startupWindow);
	return runApplication();
}

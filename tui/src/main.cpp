#include "terminalapplication.h"

#include "hgprocess.h"
#include "recentrepositories.h"
#include "repositoryfactory.h"
#include "settings.h"
#include "vcsprocess.h"

#include "assert/advanced_assert.h"
#include "compiler/compiler_warnings_control.h"
#include "ctuilogfile.h"
#include "utility/interactive_diagnostics.hpp"

DISABLE_COMPILER_WARNINGS
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSettings>
#include <QtLogging>
RESTORE_COMPILER_WARNINGS

#include <cstdio>
#include <expected>
#include <vector>

namespace {

// The repository containing `startPath`. Where no path was named, the GUI's startup setting can name the last repository instead.
std::expected<RepositoryLocation, std::vector<ProcessResult>> repositoryToOpen(const QString& startPath, bool pathWasNamed)
{
	std::expected<RepositoryLocation, std::vector<ProcessResult>> location = findRepository(startPath);
	if (location || pathWasNamed || !Settings::startsWithLastRepository())
		return location;

	const std::vector<RecentRepository> recent = RecentRepositories::list();
	if (recent.empty())
		return location;

	std::expected<RepositoryLocation, std::vector<ProcessResult>> last = findRepository(recent.front().root);
	return last ? last : location; // on failure, the error is about the folder the user is in
}

} // namespace

// On Windows the terminal UI is a DLL that the launcher exe loads and calls into, see doc/BUILD.md
#ifdef Q_OS_WIN
extern "C" __declspec(dllexport) int ggtermMain(int argc, char* argv[], const wchar_t* /*libraryDirectory*/)
#else
int main(int argc, char* argv[])
#endif
{
	disableInteractiveDiagnostics(); // Over SSH, a failed assertion's dialog would open where nobody sees it
	QCoreApplication app{ argc, argv };
	// On every way out: a launch that opens nothing may have started the hg command servers, and they outlive the repository objects
	const auto hgServersShutdown = qScopeGuard([] { Hg::shutdown(); });
	// The GUI's names: the two front ends share their settings, and the commit message drafts with them
	QCoreApplication::setOrganizationName(QStringLiteral("GoodGit"));
	QCoreApplication::setApplicationName(QStringLiteral("GoodGit"));

	QCommandLineParser parser;
	parser.setApplicationDescription(QStringLiteral("The GoodGit commit view in a terminal."));
	const QCommandLineOption helpOption{ { QStringLiteral("h"), QStringLiteral("help"), QStringLiteral("?") }, QStringLiteral("Shows this help.") };
	parser.addOption(helpOption);
	const QCommandLineOption settingsDirOption{ QStringLiteral("settings-dir"), QStringLiteral("Keeps the settings in an INI file under <folder>."), QStringLiteral("folder") };
	parser.addOption(settingsDirOption);
	// gg's option, which a gg handing over to this program passes on
	QCommandLineOption historyOption{ QStringLiteral("history") };
	historyOption.setFlags(QCommandLineOption::HiddenFromHelp);
	parser.addOption(historyOption);
	parser.addPositionalArgument(QStringLiteral("path"), QStringLiteral("A path inside the repository to open; the working folder by default."), QStringLiteral("[path]"));
	// Not process() or showHelp(): on Windows they open a message box where the program has no console window
	if (!parser.parse(QCoreApplication::arguments()))
	{
		std::fprintf(stderr, "%s\n", qUtf8Printable(parser.errorText()));
		return 1;
	}
	if (parser.isSet(helpOption))
	{
		std::fputs(qUtf8Printable(parser.helpText()), stdout);
		return 0;
	}

	if (parser.isSet(historyOption))
	{
		std::fprintf(stderr, "The history is not available in the terminal UI. Open it with gg --history where a display is available.\n");
		return 1;
	}

	if (parser.isSet(settingsDirOption))
	{
		QSettings::setDefaultFormat(QSettings::IniFormat);
		QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, parser.value(settingsDirOption));
	}

	const QStringList paths = parser.positionalArguments();
	if (paths.size() > 1)
	{
		std::fputs(qUtf8Printable(parser.helpText()), stderr);
		return 1;
	}
	const QFileInfo namedPath{ paths.value(0) };
	// A repository is found from a folder, so a file is looked up from its own
	const QString startPath = paths.isEmpty() ? QDir::currentPath()
		: QDir::cleanPath(namedPath.isFile() ? namedPath.absolutePath() : namedPath.absoluteFilePath());

	// Before the first process: the terminal is this program's alone
	Vcs::startChildrenWithoutControllingTerminal();
	const std::expected<RepositoryLocation, std::vector<ProcessResult>> location = repositoryToOpen(startPath, !paths.isEmpty());
	if (!location)
	{
		std::fprintf(stderr, "%s\n", qUtf8Printable(noRepositoryMessage(startPath, location.error())));
		return 1;
	}

	{
		// Qt's messages would draw over the screen
		const CTuiLogFile logFile{ QDir::tempPath() + QStringLiteral("/ggterm.log") };
		AdvancedAssert::setLoggingFunc([](const char* message) { qCritical("%s", message); });

		TerminalApplication terminalApplication{ *location };
		terminalApplication.run();
		terminalApplication.shutDown();
	}
	return 0;
}

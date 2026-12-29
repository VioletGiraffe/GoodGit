#include "hgprocess.h"
#include "hgcommandserver.h"
#include "hgparsers.h"
#include "settings.h"

DISABLE_COMPILER_WARNINGS
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
RESTORE_COMPILER_WARNINGS

#include <filesystem>
#include <optional>
#include <system_error>
#include <utility>

namespace {

constexpr int FindRootTimeoutMs = 10'000;

Vcs::Tool hgTool()
{
	auto environment = QProcessEnvironment::systemEnvironment();
	// No localisation, user aliases or defaults rewriting the command
	environment.insert(QStringLiteral("HGPLAIN"), QStringLiteral("1"));
	// A meter needs progress.assume-tty too: hg prints none into a pipe, whatever HGPLAIN says
	environment.insert(QStringLiteral("HGPLAINEXCEPT"), QStringLiteral("progress"));
	// hg writes and reads the local 8-bit encoding, unlike git; every decode of its output goes through
	// TextEncoding::Local, and every byte handed to it through Hg::localBytes
	return { Hg::executablePath(), QStringLiteral("hg"), std::move(environment), TextEncoding::Local };
}

// The root of the repository hg would find from `startPath`, spelled as hg spells it: the nearest folder upwards holding a .hg
// directory. Empty without one, or where startPath cannot be resolved.
QString nearestRepositoryRoot(const QString& startPath)
{
	// hg resolves its working directory before it walks up: a link inside one repository may lead into another, or out of any.
	// Not QFileInfo::canonicalFilePath(): it does not resolve a junction or a subst drive.
	std::error_code error;
	const std::filesystem::path resolved = std::filesystem::canonical(QFileInfo{ startPath }.filesystemFilePath(), error);
	if (error)
		return {};

	QDir folder{ QDir::fromNativeSeparators(QDir{ resolved }.path()) };
	while (!QFileInfo{ folder.filePath(QStringLiteral(".hg")) }.isDir())
	{
		if (!folder.cdUp())
			return {};
	}
	return folder.path();
}

} // namespace

namespace Hg {

QString executablePath()
{
	QString executable = QSettings{}.value(Settings::HgExecutableKey).toString();
	if (executable.isEmpty())
		executable = QLatin1String(Settings::HgExecutableDefault);
	return executable;
}

QStringList invariantArgs()
{
	// diff.nobinary: a binary file's diff is a one-line note (as with git) rather than the base85 patch --git
	// mode would otherwise put into the diff pane and every line count
	// ui.commitsubrepos=False: a commit never recurses into a dirty subrepo, whatever the machine's config says
	return { QStringLiteral("--config"), QStringLiteral("ui.interactive=False"),
		QStringLiteral("--config"), QStringLiteral("diff.nobinary=True"),
		QStringLiteral("--config"), QStringLiteral("ui.commitsubrepos=False") };
}

Vcs::Job* run(const QString& workDir, QStringList args, const QObject* context, Vcs::Callback callback,
	QByteArray stdinData, Transport transport)
{
	args = invariantArgs() + args; // global options come before the subcommand
	if (transport != Transport::Process)
	{
		return HgServerPool::instance().run(hgTool(), workDir, std::move(args), context, std::move(callback), std::move(stdinData),
			/*freshRepository=*/transport == Transport::ServerFreshRepository);
	}
	return Vcs::run(hgTool(), workDir, std::move(args), context, std::move(callback), std::move(stdinData));
}

std::expected<QString, ProcessResult> findRoot(const QString& startPath)
{
	const Vcs::Tool tool = hgTool();
	const QStringList args = invariantArgs() << QStringLiteral("root");
	const QDeadlineTimer deadline{ FindRootTimeoutMs };

	std::optional<ProcessResult> result;
	if (const QString root = nearestRepositoryRoot(startPath); !root.isEmpty())
		result = HgServerPool::instance().runOpeningLookup(tool, root, args, deadline);
	if (!result)
		result = Vcs::runSync(tool, startPath, args, int(deadline.remainingTime()));
	if (!result->ok)
		return std::unexpected(*std::move(result));

	// hg prints a native path, and everything downstream is forward-slashed
	return QDir::fromNativeSeparators(textFromOutput(result->out.trimmed()));
}

void shutdown()
{
	HgServerPool::instance().shutdown();
}

void repositoryOpened(const QString& root)
{
	HgServerPool::instance().repositoryOpened(root);
}

void repositoryClosed(const QString& root)
{
	HgServerPool::instance().repositoryClosed(root);
}

QByteArray localBytes(const QString& text)
{
	QByteArray bytes;
	qsizetype runStart = 0; // the text between lone surrogates, encoded as one run
	for (qsizetype i = 0; i < text.size(); ++i)
	{
		const QChar c = text.at(i);
		if (c.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate())
		{
			++i; // a valid pair; its low half is not a lone surrogate
			continue;
		}
		const char16_t unit = c.unicode();
		if (unit < 0xDC80 || unit > 0xDCFF)
			continue;
		bytes += QStringView{ text }.mid(runStart, i - runStart).toLocal8Bit();
		bytes += char(unit & 0xFF);
		runStart = i + 1;
	}
	if (runStart == 0)
		return text.toLocal8Bit();
	bytes += QStringView{ text }.mid(runStart).toLocal8Bit();
	return bytes;
}

} // namespace Hg

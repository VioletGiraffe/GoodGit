#include "launchrequest.h"

DISABLE_COMPILER_WARNINGS
#include <QObject>
RESTORE_COMPILER_WARNINGS

#include <algorithm>

namespace {

constexpr QLatin1StringView HistoryOption{ "--history" };
constexpr QLatin1StringView SmokeTestOption{ "--smoke-test" };

bool isOption(const QString& argument)
{
	return argument.startsWith(QLatin1String("--"));
}

} // namespace

std::expected<LaunchRequest, QString> parseLaunchArguments(const QStringList& arguments)
{
	if (arguments.isEmpty())
		return LaunchRequest{};

	const QString& first = arguments.front();
	const QStringList paths = first == HistoryOption || first == SmokeTestOption ? arguments.mid(1) : arguments;
	if (const auto option = std::ranges::find_if(paths, isOption); option != paths.end())
		return std::unexpected(QObject::tr("Unknown option '%1'.").arg(*option));

	if (first == HistoryOption)
		return LaunchRequest{ .kind = LaunchRequest::Kind::History, .paths = paths };

	if (first == SmokeTestOption)
	{
		if (paths.size() != 1)
			return std::unexpected(QObject::tr("%1 takes one repository path.").arg(SmokeTestOption));
		return LaunchRequest{ .kind = LaunchRequest::Kind::SmokeTest, .paths = paths };
	}

	if (paths.size() > 1)
		return std::unexpected(QObject::tr("One repository opens at a time: give one path, or several after %1.").arg(HistoryOption));
	return LaunchRequest{ .kind = LaunchRequest::Kind::Commit, .paths = paths };
}

QString launchUsage()
{
	return QObject::tr(
		"gg [path]\n"
		"    Opens the repository containing the path, or the current directory.\n"
		"gg %1 [path...]\n"
		"    Opens that repository's history, narrowed to the given files and folders.").arg(HistoryOption);
}

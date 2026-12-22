#include "launchrequest.h"

#include "qtcore_helpers/displayformatting.hpp"

DISABLE_COMPILER_WARNINGS
#include <QObject>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <cstring>

namespace {

constexpr QLatin1StringView HistoryOption{ "--history" };
constexpr QLatin1StringView SmokeTestOption{ "--smoke-test" };

// A single dash too: Qt's own options take one (-style), and a launch forwarded before QApplication still holds them
bool isOption(const QString& argument)
{
	return argument.startsWith(QLatin1Char('-'));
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
		"    Opens that repository's history, narrowed to the given files and folders.\n"
		"%2 [path]\n"
		"    Opens the repository in the terminal.").arg(HistoryOption, textForPlatform("ggterm", "gg --tui", "gg --tui"));
}

// The working directory, then each argument, separated by NUL, which no path or argument holds.
// UTF-16 as QString holds it: a file name may hold an unpaired surrogate, which UTF-8 would replace.
QByteArray encodedForwardedLaunch(const ForwardedLaunch& launch)
{
	QString text = launch.workingDirectory;
	for (const QString& argument : launch.arguments)
		text.append(QChar{ u'\0' }).append(argument);
	return QByteArray{ reinterpret_cast<const char*>(text.utf16()), text.size() * qsizetype{ sizeof(char16_t) } };
}

std::optional<ForwardedLaunch> decodedForwardedLaunch(QByteArrayView message)
{
	if (message.isEmpty() || message.size() % qsizetype{ sizeof(char16_t) } != 0)
		return std::nullopt;

	// Copied: the message's bytes need not be aligned for char16_t
	QString text{ message.size() / qsizetype{ sizeof(char16_t) }, Qt::Uninitialized };
	std::memcpy(text.data(), message.data(), static_cast<size_t>(message.size()));
	const QStringList items = text.split(QChar{ u'\0' });
	return ForwardedLaunch{ .workingDirectory = items.front(), .arguments = items.mid(1) };
}

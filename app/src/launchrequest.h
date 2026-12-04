#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
#include <QString>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <expected>
#include <optional>

// What one launch of the application asks for, read from its command line (launchUsage())
struct LaunchRequest
{
	enum class Kind : uint8_t
	{
		Commit,    // the commit window of the repository containing the path, or the working directory
		History,   // that repository's history, narrowed to the paths where any are given
		SmokeTest, // see smoketest.h
	};

	Kind kind = Kind::Commit;
	// As given: absolute, or relative to the launch's working directory. Commit holds at most one, SmokeTest exactly one.
	QStringList paths;
};

// `arguments` without the program name. Fails with a sentence to report on an unknown option or a wrong number of paths.
[[nodiscard]] std::expected<LaunchRequest, QString> parseLaunchArguments(const QStringList& arguments);

// The command line synopsis, shown with a parse failure
[[nodiscard]] QString launchUsage();

// A launch handed to the primary instance, which opens it as a launch of its own (doc/repositories.md)
struct ForwardedLaunch
{
	QString workingDirectory;
	QStringList arguments; // without the program name
};

[[nodiscard]] QByteArray encodedForwardedLaunch(const ForwardedLaunch& launch);
// Absent where `message` cannot be an encoding: empty, or an odd number of bytes
[[nodiscard]] std::optional<ForwardedLaunch> decodedForwardedLaunch(QByteArrayView message);

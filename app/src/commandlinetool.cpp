#include "commandlinetool.h"

#include "compiler/compiler_warnings_control.h"
#include "dialogs/messagedialog.h"
#include "system/appimage.hpp"
#include "system/commandlink.hpp"
#include "system/processfilepath.hpp"

DISABLE_COMPILER_WARNINGS
#include <QFile>
#include <QFileInfo>
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <expected>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

QString toQString(const std::filesystem::path& path)
{
	return QFile::decodeName(path.c_str());
}

std::filesystem::path linkFilePath()
{
	return commandLinkPath("gg");
}

// Appends how to get the link's directory on PATH where it is not
QString withNoticeIfNotOnPath(const QString& message)
{
#ifndef Q_OS_MACOS // a macOS GUI app does not inherit the terminal's PATH, so its own says nothing about it
	if (const std::filesystem::path directory = linkFilePath().parent_path(); !isFolderOnPath(directory))
		return message + QStringLiteral("\n\n%1 is not on PATH. A new login may add it; if not, add it to PATH in your shell's startup file.").arg(toQString(directory));
#endif
	return message;
}

// Both the value and the error are messages for the user. The value also covers the outcomes where nothing
// was done: already installed, or cancelled.
std::expected<QString, QString> installCommandLineTool()
{
	const QString link = toQString(linkFilePath());

	// Inside an AppImage the executable sits in a mount that is gone once the app exits
	const std::filesystem::path appImage = runningAppImagePath();
	std::error_code error;
	const std::filesystem::path target = std::filesystem::canonical(appImage.empty() ? processFilePath() : appImage, error);
	if (error) // moved or deleted while running
		return std::unexpected(QStringLiteral("Could not locate this copy of GoodGit: %1").arg(QString::fromLocal8Bit(error.message().c_str())));

	const std::expected<CommandLinkOutcome, CommandLinkError> result = installCommandLink(linkFilePath(), target);
	if (!result)
	{
		const std::string& details = result.error().details;
		switch (result.error().reason)
		{
		case CommandLinkError::Reason::NotALink:
			return std::unexpected(QStringLiteral("%1 already exists and is not a symbolic link.\n\nRemove it first if you want it to launch GoodGit.").arg(link));
		case CommandLinkError::Reason::LinksElsewhere:
			return std::unexpected(QStringLiteral("%1 already points at %2.\n\nRemove it first if you want it to launch GoodGit.").arg(link, toQString(details)));
		case CommandLinkError::Reason::SystemError:
			break;
		}
		return std::unexpected(QStringLiteral("Could not create %1: %2").arg(link, QString::fromLocal8Bit(details.c_str())));
	}

	switch (*result)
	{
	case CommandLinkOutcome::AlreadyInstalled:
		return withNoticeIfNotOnPath(QStringLiteral("%1 already points at this copy of GoodGit.").arg(link));
	case CommandLinkOutcome::Cancelled:
		return QStringLiteral("Cancelled - %1 was not created.").arg(link);
	case CommandLinkOutcome::Created:
		break;
	}
	return withNoticeIfNotOnPath(QStringLiteral("The gg command is now available: %1").arg(link));
}

}

bool commandLineToolLinkMissingOrBroken()
{
	return !QFileInfo::exists(toQString(linkFilePath())); // follows the link, so a dangling one reads as absent
}

void installCommandLineToolAndReport(QWidget* dialogParent)
{
	const std::expected<QString, QString> result = installCommandLineTool();
	MessageDialog::notice(dialogParent, QStringLiteral("Command line tool"), result ? *result : result.error(), {},
		result ? QMessageBox::Information : QMessageBox::Warning);
}

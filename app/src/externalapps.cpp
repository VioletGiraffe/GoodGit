#include "externalapps.h"

#include "qtcore_helpers/displayformatting.hpp"

DISABLE_COMPILER_WARNINGS
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QUrl>
RESTORE_COMPILER_WARNINGS

QString openInFileManagerActionText()
{
	return textForPlatform("Open in &Explorer", "Open in &Finder", "Open in &file manager");
}

QString showInFileManagerActionText()
{
	return textForPlatform("Show in &Explorer", "&Reveal in Finder", "Show in &file manager");
}

QString trashName()
{
	return textForPlatform("Recycle Bin", "Trash", "Trash");
}

void openInFileManager(const QString& directory)
{
	QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
}

void showInFileManager(const QString& path)
{
#ifdef Q_OS_WIN
	QProcess::startDetached(QStringLiteral("explorer"), { QStringLiteral("/select,") + QDir::toNativeSeparators(path) });
#elif defined Q_OS_MACOS
	QProcess::startDetached(QStringLiteral("open"), { QStringLiteral("-R"), path });
#else
	openInFileManager(QFileInfo{ path }.absolutePath());
#endif
}

#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
RESTORE_COMPILER_WARNINGS

// Handing a path to the platform's file manager.
// The action texts name it and the operation as each platform's users do.

[[nodiscard]] QString openInFileManagerActionText();
[[nodiscard]] QString showInFileManagerActionText();
// Where QFile::moveToTrash() puts a file, named as the platform's file manager shows it
[[nodiscard]] QString trashName();

// Opens a file manager window on `directory`
void openInFileManager(const QString& directory);

// Opens the directory holding `path` with `path` selected in it. Selecting is Windows and macOS only:
// elsewhere the directory alone is opened.
void showInFileManager(const QString& path);

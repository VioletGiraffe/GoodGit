#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <optional>

class CommitWindow;
class QWidget;
class WelcomeWindow;
struct RepositoryLocation;

// Opening a repository in a window, from the command line, the current directory, the recent list, a chosen
// folder or a dropped one.
// One window per repository. The recent list is updated on every open.
// Each open returns the window now showing the repository, or nullptr with the failure already reported.

// The window already open on it, raised, or a new one; never null. Records the open.
CommitWindow* openRepositoryWindow(const RepositoryLocation& location);

// findRepository(), reporting a path that no kind claims. Empty with the failure already reported.
[[nodiscard]] std::optional<RepositoryLocation> findRepositoryAt(const QString& path, QWidget* dialogParent);

// Opens the repository containing `path`, whichever kind claims it. Reports a path that none does.
CommitWindow* openRepositoryWindowAt(const QString& path, QWidget* dialogParent);

// For a submodule row: `root` must be the repository's own root. Refused when discovery resolves elsewhere -
// an uninitialized submodule's empty directory answers as the parent, and showing the parent in its place
// would only look like the submodule opened.
// Empty with the failure already reported.
[[nodiscard]] std::optional<RepositoryLocation> findSubmoduleRepository(const QString& root, QWidget* dialogParent);

// Opens the repository findSubmoduleRepository() finds
CommitWindow* openSubmoduleRepositoryWindow(const QString& root, QWidget* dialogParent);

// The same for a root from the recent list; on failure offers to drop the entry
CommitWindow* openRecentRepository(const QString& root, QWidget* dialogParent);

// Asks for a directory and opens the repository containing it. Null when cancelled, as when nothing claimed it.
CommitWindow* browseForRepository(QWidget* dialogParent);

// What a finished scan reports. A scan that added nothing says why either way; ExceptAdditions is for a
// caller that shows the recent list itself, where the new rows are the report.
enum class ScanReport { Everything, ExceptAdditions };

// Asks for a folder and adds the repositories one level inside it to the recent list, opening none, each
// placed by when it was last worked in and carrying the submodules it declares.
// Returns once the queries are away: see findRepositoriesInFolder() for what they cost.
void scanFolderForRepositories(QWidget* dialogParent, ScanReport report = ScanReport::Everything);

// Asks first, and drops every entry. The repositories themselves are untouched.
void clearRecentRepositories(QWidget* dialogParent);

// The welcome window, raised if one is already up. It deletes itself when closed, and any open through
// openRepositoryWindow() closes it.
WelcomeWindow* showWelcomeWindow();

// Opens the repository containing any folder dropped on `target`, framing it while the drag hovers; its window
// is the dialogs' parent. Repeat for a child that accepts drops itself: a drag over it never reaches the window.
void acceptRepositoryFolderDrops(QWidget* target);

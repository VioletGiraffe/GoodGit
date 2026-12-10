#pragma once

// Which Explorer menu commands a selection gets, and the gg command lines they run (doc/repositories.md).
// No Windows API: the filesystem is reached only through a MarkerProbe, so the tests need no disk.

#include <functional>
#include <string>
#include <vector>

namespace ShellMenu {

struct SelectedItem
{
	std::wstring path; // absolute and backslash-separated, as Explorer gives it
	bool isFolder = false;
};

// True when `folder` holds a .git or .hg entry, directory or file
using MarkerProbe = std::function<bool(const std::wstring& folder)>;

// True when every item is in one repository: the nearest folder holding a marker, a folder item itself first.
// False for an empty selection, an item outside any repository, and an item inside a .git or .hg directory.
// Probes each folder at most once.
[[nodiscard]] bool inOneRepository(const std::vector<SelectedItem>& items, const MarkerProbe& holdsMarker);

enum class Command { Commit, History };

// The command line running `command` on `items` through the gg.exe at `ggPath`; `items` is not empty.
// Commit takes the first item only. Empty when the line is too long for CreateProcess.
[[nodiscard]] std::wstring commandLine(const std::wstring& ggPath, Command command, const std::vector<SelectedItem>& items);

} // namespace ShellMenu

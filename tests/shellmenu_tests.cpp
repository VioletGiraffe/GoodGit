#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"
RESTORE_COMPILER_WARNINGS

#include "menucommands.h"

#include <Windows.h>
#include <shellapi.h> // CommandLineToArgvW

#pragma comment(lib, "shell32.lib")

#include <set>
#include <string>
#include <vector>

using ShellMenu::Command;
using ShellMenu::SelectedItem;

namespace {

struct FakeDisk
{
	std::set<std::wstring> repositoryRoots;
	std::vector<std::wstring> probed;

	bool inOneRepository(const std::vector<SelectedItem>& items)
	{
		return ShellMenu::inOneRepository(items, [this](const std::wstring& folder) {
			probed.push_back(folder);
			return repositoryRoots.contains(folder);
		});
	}
};

SelectedItem file(std::wstring path)
{
	return { std::move(path), false };
}

SelectedItem folder(std::wstring path)
{
	return { std::move(path), true };
}

std::vector<std::wstring> splitAsWindowsDoes(const std::wstring& commandLine)
{
	int count = 0;
	wchar_t** const arguments = CommandLineToArgvW(commandLine.c_str(), &count);
	REQUIRE(arguments);
	std::vector<std::wstring> list{ arguments, arguments + count };
	LocalFree(arguments);
	return list;
}

const std::wstring GgPath = L"C:\\Program Files\\GoodGit\\gg.exe";

} // namespace

TEST_CASE("Items anywhere inside one repository are in one repository", "[shellmenu]")
{
	FakeDisk disk{ { L"C:\\repo" } };
	CHECK(disk.inOneRepository({ file(L"C:\\repo\\src\\main.cpp") }));
	CHECK(disk.inOneRepository({ folder(L"C:\\repo") }));
	CHECK(disk.inOneRepository({ folder(L"C:\\repo\\src") }));
	CHECK(disk.inOneRepository({ folder(L"C:\\repo"), file(L"C:\\repo\\a.txt"), folder(L"C:\\repo\\src\\deep") }));
}

TEST_CASE("A selection reaching outside its repository gets no commands", "[shellmenu]")
{
	FakeDisk disk{ { L"C:\\repo" } };
	CHECK_FALSE(disk.inOneRepository({}));
	CHECK_FALSE(disk.inOneRepository({ file(L"C:\\other\\a.txt") }));
	CHECK_FALSE(disk.inOneRepository({ folder(L"C:\\") }));
	CHECK_FALSE(disk.inOneRepository({ file(L"C:\\repo\\a.txt"), file(L"C:\\other\\b.txt") }));
}

TEST_CASE("A nested repository is separate from the one around it", "[shellmenu]")
{
	FakeDisk disk{ { L"C:\\repo", L"C:\\repo\\module" } };
	CHECK(disk.inOneRepository({ folder(L"C:\\repo\\module") }));
	CHECK(disk.inOneRepository({ file(L"C:\\repo\\module\\a.txt") }));
	CHECK_FALSE(disk.inOneRepository({ folder(L"C:\\repo\\module"), file(L"C:\\repo\\a.txt") }));
}

TEST_CASE("Items inside a .git or .hg directory get no commands", "[shellmenu]")
{
	FakeDisk disk{ { L"C:\\repo" } };
	CHECK_FALSE(disk.inOneRepository({ folder(L"C:\\repo\\.git") }));
	CHECK_FALSE(disk.inOneRepository({ file(L"C:\\repo\\.hg\\hgrc") }));
	CHECK_FALSE(disk.inOneRepository({ file(L"C:\\repo\\.GIT\\config") }));
	CHECK(disk.inOneRepository({ folder(L"C:\\repo\\.github") }));
}

TEST_CASE("The walk up ends at the drive root or the network share", "[shellmenu]")
{
	FakeDisk rooted{ { L"D:\\", L"\\\\server\\share" } };
	CHECK(rooted.inOneRepository({ file(L"D:\\a.txt") }));
	CHECK(rooted.inOneRepository({ folder(L"D:\\") }));
	CHECK(rooted.inOneRepository({ file(L"\\\\server\\share\\dir\\a.txt") }));

	FakeDisk empty;
	CHECK_FALSE(empty.inOneRepository({ file(L"C:\\a\\b.txt") }));
	CHECK(empty.probed == std::vector<std::wstring>{ L"C:\\a", L"C:\\" });

	empty.probed.clear();
	CHECK_FALSE(empty.inOneRepository({ file(L"\\\\server\\share\\dir\\a.txt") }));
	CHECK(empty.probed == std::vector<std::wstring>{ L"\\\\server\\share\\dir", L"\\\\server\\share" });
}

TEST_CASE("A selection probes each folder once", "[shellmenu]")
{
	FakeDisk disk{ { L"C:\\repo" } };
	std::vector<SelectedItem> items;
	for (int i = 0; i < 100; ++i)
		items.push_back(file(L"C:\\repo\\src\\file" + std::to_wstring(i)));
	items.push_back(folder(L"C:\\repo\\src"));

	REQUIRE(disk.inOneRepository(items));
	CHECK(disk.probed == std::vector<std::wstring>{ L"C:\\repo\\src", L"C:\\repo" });
}

TEST_CASE("The command lines split back into the selected paths", "[shellmenu]")
{
	const std::vector<SelectedItem> items{
		folder(L"C:\\"),
		file(L"C:\\dir with spaces\\a b.txt"),
		folder(L"\\\\server\\share\\dir"),
		file(L"x\\\"y\\\\"), // no path holds a quote, but the quoting covers one
	};

	CHECK(splitAsWindowsDoes(ShellMenu::commandLine(GgPath, Command::History, items))
		== std::vector<std::wstring>{ GgPath, L"--history", L"C:\\", L"C:\\dir with spaces\\a b.txt", L"\\\\server\\share\\dir", L"x\\\"y\\\\" });
	CHECK(splitAsWindowsDoes(ShellMenu::commandLine(GgPath, Command::Commit, items)) == std::vector<std::wstring>{ GgPath, L"C:\\" });
}

TEST_CASE("A History command line too long for CreateProcess is empty", "[shellmenu]")
{
	std::vector<SelectedItem> items;
	const std::wstring longName(200, L'x');
	for (int i = 0; i < 200; ++i)
		items.push_back(file(L"C:\\repo\\" + longName + std::to_wstring(i)));

	CHECK(ShellMenu::commandLine(GgPath, Command::History, items).empty());
	CHECK_FALSE(ShellMenu::commandLine(GgPath, Command::Commit, items).empty());
}

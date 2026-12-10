#include "menucommands.h"

#include <algorithm>
#include <cwctype>
#include <map>
#include <optional>
#include <string_view>

namespace ShellMenu {
namespace {

// CreateProcess takes at most this many characters, the terminating null included
constexpr size_t MaxCommandLineLength = 32'767;

bool equalsIgnoringCase(std::wstring_view a, std::wstring_view b)
{
	return std::ranges::equal(a, b, [](wchar_t x, wchar_t y) { return std::towlower(x) == std::towlower(y); });
}

// The length of the volume root: "C:\" or "\\server\share". Zero for any other form.
size_t rootLength(std::wstring_view path)
{
	if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\')
		return 3;
	if (!path.starts_with(L"\\\\"))
		return 0;

	const size_t serverEnd = path.find(L'\\', 2);
	if (serverEnd == std::wstring_view::npos)
		return path.size();
	const size_t shareEnd = path.find(L'\\', serverEnd + 1);
	return shareEnd == std::wstring_view::npos ? path.size() : shareEnd;
}

// Absent for a volume root
std::optional<std::wstring> parentFolder(const std::wstring& path)
{
	const size_t root = rootLength(path);
	const size_t separator = path.find_last_of(L'\\');
	if (path.size() <= root || separator == std::wstring::npos)
		return std::nullopt;
	return path.substr(0, std::max(separator, root)); // "C:\a" -> "C:\", keeping the root's own separator
}

bool insideMetadataDirectory(std::wstring_view path)
{
	for (size_t start = 0; start <= path.size();)
	{
		const size_t end = std::min(path.find(L'\\', start), path.size());
		const std::wstring_view component = path.substr(start, end - start);
		if (equalsIgnoringCase(component, L".git") || equalsIgnoringCase(component, L".hg"))
			return true;
		start = end + 1;
	}
	return false;
}

// The repository root above every folder walked so far, absent where there is none
using RootsByFolder = std::map<std::wstring, std::optional<std::wstring>>;

std::optional<std::wstring> repositoryRoot(const std::wstring& startFolder, const MarkerProbe& holdsMarker, RootsByFolder& walked)
{
	std::vector<std::wstring> newlyWalked;
	std::optional<std::wstring> root;
	for (std::optional<std::wstring> folder = startFolder; folder; folder = parentFolder(*folder))
	{
		if (const auto known = walked.find(*folder); known != walked.end())
		{
			root = known->second;
			break;
		}
		newlyWalked.push_back(*folder);
		if (holdsMarker(*folder))
		{
			root = *folder;
			break;
		}
	}

	for (std::wstring& folder : newlyWalked)
		walked.emplace(std::move(folder), root);
	return root;
}

// Quoted for CommandLineToArgvW and the CRT: backslashes are literal except in a run that ends at a quote, the closing one included
std::wstring quoted(std::wstring_view argument)
{
	std::wstring result{ L'"' };
	for (size_t i = 0;;)
	{
		size_t backslashes = 0;
		for (; i < argument.size() && argument[i] == L'\\'; ++i)
			++backslashes;

		if (i == argument.size())
		{
			result.append(backslashes * 2, L'\\');
			break;
		}

		const bool quote = argument[i] == L'"';
		result.append(quote ? backslashes * 2 + 1 : backslashes, L'\\');
		result += argument[i++];
	}
	result += L'"';
	return result;
}

} // namespace

bool inOneRepository(const std::vector<SelectedItem>& items, const MarkerProbe& holdsMarker)
{
	if (items.empty())
		return false;

	RootsByFolder walked;
	std::optional<std::wstring> commonRoot;
	for (const SelectedItem& item : items)
	{
		if (insideMetadataDirectory(item.path))
			return false;

		const std::optional<std::wstring> start = item.isFolder ? std::optional{ item.path } : parentFolder(item.path);
		if (!start)
			return false;

		const std::optional<std::wstring> root = repositoryRoot(*start, holdsMarker, walked);
		if (!root || (commonRoot && !equalsIgnoringCase(*root, *commonRoot)))
			return false;
		commonRoot = root;
	}
	return true;
}

std::wstring commandLine(const std::wstring& ggPath, Command command, const std::vector<SelectedItem>& items)
{
	std::wstring line = quoted(ggPath);
	if (command == Command::Commit)
		line += L' ' + quoted(items.front().path);
	else
	{
		line += L" --history";
		for (const SelectedItem& item : items)
			line += L' ' + quoted(item.path);
	}
	return line.size() < MaxCommandLineLength ? line : std::wstring{};
}

} // namespace ShellMenu

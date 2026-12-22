// Loads the application's DLL from the lib directory beside this executable and runs it. Only this executable's own
// directory goes on PATH: lib holds the Qt DLLs, and a PATH entry for it would offer them to every process's
// DLL search.
// Built twice: gg.exe for the app (launcher.pro), ggterm.exe for the terminal UI (terminallauncher.pro).

#include <Windows.h>

#include <fcntl.h>    // _O_U16TEXT
#include <io.h>       // _setmode
#include <stdio.h>
#include <stdlib.h>   // __argc, __argv
#include <string>

namespace {

constexpr const wchar_t* LibraryDirectoryName = L"lib";
#ifdef TERMINAL_LAUNCHER
constexpr const wchar_t* ApplicationFileName = L"ggterm.dll";
constexpr const char* EntryPointName = "ggtermMain";
#else
constexpr const wchar_t* ApplicationFileName = L"gg.dll";
constexpr const char* EntryPointName = "ggMain";
#endif

using EntryPoint = int (*)(int argc, char* argv[], const wchar_t* libraryDirectory);

std::wstring ownExecutablePath()
{
	std::wstring path(MAX_PATH, L'\0');
	for (;;)
	{
		const DWORD length = ::GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
		if (length == 0)
			return {};

		if (length < path.size()) // truncation returns the buffer size, never less
		{
			path.resize(length);
			return path;
		}

		path.resize(path.size() * 2);
	}
}

bool removeLastPathComponent(std::wstring& path)
{
	const size_t separator = path.find_last_of(L'\\');
	if (separator == std::wstring::npos)
		return false;

	path.resize(separator);
	return true;
}

int reportFailure(const std::wstring& message)
{
#ifdef TERMINAL_LAUNCHER
	::_setmode(::_fileno(stderr), _O_U16TEXT); // otherwise the output stops at the first character outside Latin-1, such as in the path
	::fwprintf(stderr, L"%s\n", message.c_str());
#else
	::MessageBoxW(nullptr, message.c_str(), L"GoodGit", MB_ICONERROR | MB_OK);
#endif
	return 1;
}

}

#ifdef TERMINAL_LAUNCHER
int main()
#else
// WinMain, not wWinMain: the wide CRT startup leaves __argv null
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
#endif
{
	// <install dir>\<this executable> -> <install dir>\lib
	std::wstring libraryDirectory = ownExecutablePath();
	if (libraryDirectory.empty() || !removeLastPathComponent(libraryDirectory))
		return reportFailure(L"Could not locate the GoodGit installation directory.");

	libraryDirectory += L'\\';
	libraryDirectory += LibraryDirectoryName;

	// The altered search path finds the Qt DLLs beside the application's DLL. Not SetDllDirectory: child processes inherit it.
	// Every Qt DLL that a plugin imports must be an import of the application's DLL too: a plugin loaded later finds only the ones already loaded.
	const std::wstring application = libraryDirectory + L'\\' + ApplicationFileName;
	const HMODULE module = ::LoadLibraryExW(application.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!module)
		return reportFailure(L"Could not load " + application);

	const EntryPoint entryPoint = reinterpret_cast<EntryPoint>(::GetProcAddress(module, EntryPointName));
	if (!entryPoint)
		return reportFailure(L"Could not find the entry point in " + application);

	// Not unloaded: the module's static destructors then run at process exit, as an exe's do
	return entryPoint(__argc, __argv, libraryDirectory.c_str());
}

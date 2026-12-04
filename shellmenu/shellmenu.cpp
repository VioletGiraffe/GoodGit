// The Explorer context menu commands "Commit in GoodGit" and "History in GoodGit": an in-process COM server for the
// verbs installer.iss registers, see doc/repositories.md.
// Runs inside Explorer and inside every process that shows a file dialog:
// - no exception crosses the COM boundary;
// - it starts no thread and no process but the gg.exe beside it.

#include "menucommands.h"

#include <Windows.h>
#include <ShObjIdl.h> // IExplorerCommand
#include <Shlwapi.h>  // SHStrDupW
#include <wrl/client.h>

#include <atomic>
#include <memory>
#include <new>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using ShellMenu::Command;
using ShellMenu::SelectedItem;

namespace {

// The ExplorerCommandHandler values installer.iss registers
constexpr CLSID CommitCommandId{ 0xB7793813, 0xAAB8, 0x4585, { 0x9C, 0xEA, 0x45, 0x32, 0xD5, 0x94, 0x98, 0xB2 } };
constexpr CLSID HistoryCommandId{ 0x06EFDA21, 0x2B22, 0x4192, { 0xBD, 0x37, 0xF3, 0x33, 0x4B, 0xDC, 0x74, 0x51 } };

HMODULE thisModule = nullptr;

// Live objects plus LockServer locks: Explorer unloads the DLL once this is zero
std::atomic<long> moduleReferences{ 0 };

struct CoTaskMemDeleter
{
	void operator()(void* memory) const noexcept { CoTaskMemFree(memory); }
};
using CoTaskString = std::unique_ptr<wchar_t, CoTaskMemDeleter>;

template <typename Body>
HRESULT guarded(Body&& body) noexcept
{
	try
	{
		return body();
	}
	catch (const std::bad_alloc&)
	{
		return E_OUTOFMEMORY;
	}
	catch (...)
	{
		return E_UNEXPECTED;
	}
}

// The directory of this DLL, where gg.exe is too. Empty on failure.
std::wstring installationDirectory()
{
	std::wstring path(MAX_PATH, L'\0');
	for (;;)
	{
		const DWORD length = GetModuleFileNameW(thisModule, path.data(), static_cast<DWORD>(path.size()));
		if (length == 0)
			return {};

		if (length < path.size()) // truncation returns the buffer size, never less
		{
			path.resize(length);
			break;
		}
		path.resize(path.size() * 2);
	}

	const size_t separator = path.find_last_of(L'\\');
	return separator == std::wstring::npos ? std::wstring{} : path.substr(0, separator);
}

// Extended-length form: a folder deeper than MAX_PATH is probed too
std::wstring extendedLengthPath(const std::wstring& path)
{
	if (path.starts_with(L"\\\\?\\"))
		return path;
	if (path.starts_with(L"\\\\"))
		return L"\\\\?\\UNC\\" + path.substr(2);
	return L"\\\\?\\" + path;
}

// Fails a probe of a drive without media quietly: a host process may leave the system's "insert a disk" box enabled
class QuietDriveErrors
{
public:
	QuietDriveErrors() noexcept : _changed{ SetThreadErrorMode(GetThreadErrorMode() | SEM_FAILCRITICALERRORS, &_previous) != FALSE } {}

	~QuietDriveErrors()
	{
		if (_changed)
			SetThreadErrorMode(_previous, nullptr);
	}

	QuietDriveErrors(const QuietDriveErrors&) = delete;
	QuietDriveErrors& operator=(const QuietDriveErrors&) = delete;

private:
	DWORD _previous = 0;
	const bool _changed;
};

bool holdsRepositoryMarker(const std::wstring& folder)
{
	std::wstring prefix = extendedLengthPath(folder);
	if (!prefix.ends_with(L'\\'))
		prefix += L'\\';

	const QuietDriveErrors quiet;
	const auto exists = [](const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; };
	return exists(prefix + L".git") || exists(prefix + L".hg");
}

// Empty when any item has no filesystem path: a file inside a zip, a virtual folder
std::vector<SelectedItem> selectedItems(IShellItemArray* items)
{
	DWORD count = 0;
	if (!items || FAILED(items->GetCount(&count)))
		return {};

	std::vector<SelectedItem> selection;
	selection.reserve(count);
	for (DWORD i = 0; i < count; ++i)
	{
		ComPtr<IShellItem> item;
		if (FAILED(items->GetItemAt(i, &item)))
			return {};

		PWSTR path = nullptr;
		if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
			return {};
		const CoTaskString ownedPath{ path };

		// A zip file is a shell folder too, and the only kind that is also a stream
		SFGAOF attributes = 0;
		if (FAILED(item->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM, &attributes)))
			return {};
		selection.push_back({ path, (attributes & SFGAO_FOLDER) && !(attributes & SFGAO_STREAM) });
	}
	return selection;
}

// IUnknown for an object implementing `Interface`, created with one reference. Counts in moduleReferences while it lives.
template <typename Interface>
class ComObject : public Interface
{
public:
	ComObject() noexcept { ++moduleReferences; }
	virtual ~ComObject() { --moduleReferences; }

	ComObject(const ComObject&) = delete;
	ComObject& operator=(const ComObject&) = delete;

	IFACEMETHODIMP QueryInterface(REFIID iid, void** object) override
	{
		if (!object)
			return E_POINTER;
		if (iid != __uuidof(IUnknown) && iid != __uuidof(Interface))
		{
			*object = nullptr;
			return E_NOINTERFACE;
		}
		*object = static_cast<Interface*>(this);
		AddRef();
		return S_OK;
	}

	IFACEMETHODIMP_(ULONG) AddRef() override { return ++_references; }

	IFACEMETHODIMP_(ULONG) Release() override
	{
		const ULONG references = --_references;
		if (references == 0)
			delete this;
		return references;
	}

private:
	std::atomic<ULONG> _references{ 1 };
};

// A new `Object` made from `command`, queried for `iid`
template <typename Object>
HRESULT createObject(Command command, REFIID iid, void** object)
{
	auto* const created = new (std::nothrow) Object{ command };
	if (!created)
		return E_OUTOFMEMORY;
	const HRESULT result = created->QueryInterface(iid, object);
	created->Release(); // the reference it was created with: only the caller's, if any, remains
	return result;
}

class ExplorerCommand final : public ComObject<IExplorerCommand>
{
public:
	explicit ExplorerCommand(Command command) noexcept : _command{ command } {}

	IFACEMETHODIMP GetTitle(IShellItemArray*, LPWSTR* title) override
	{
		return SHStrDupW(_command == Command::Commit ? L"Commit in GoodGit" : L"History in GoodGit", title);
	}

	IFACEMETHODIMP GetIcon(IShellItemArray*, LPWSTR* icon) override
	{
		*icon = nullptr;
		return guarded([&] {
			const std::wstring directory = installationDirectory();
			return directory.empty() ? E_FAIL : SHStrDupW((directory + L"\\gg.exe,0").c_str(), icon);
		});
	}

	IFACEMETHODIMP GetToolTip(IShellItemArray*, LPWSTR* toolTip) override
	{
		*toolTip = nullptr;
		return E_NOTIMPL;
	}

	IFACEMETHODIMP GetCanonicalName(GUID* name) override
	{
		*name = _command == Command::Commit ? CommitCommandId : HistoryCommandId;
		return S_OK;
	}

	IFACEMETHODIMP GetState(IShellItemArray* items, BOOL /*okToBeSlow*/, EXPCMDSTATE* state) override
	{
		*state = ECS_HIDDEN;
		return guarded([&] {
			if (!commandLineFor(items, installationDirectory()).empty())
				*state = ECS_ENABLED;
			return S_OK;
		});
	}

	IFACEMETHODIMP Invoke(IShellItemArray* items, IBindCtx*) override
	{
		return guarded([&] { return launch(items); });
	}

	IFACEMETHODIMP GetFlags(EXPCMDFLAGS* flags) override
	{
		// Separators around the pair: Commit comes first, the two verbs sorting together by key name
		*flags = _command == Command::Commit ? ECF_SEPARATORBEFORE : ECF_SEPARATORAFTER;
		return S_OK;
	}

	IFACEMETHODIMP EnumSubCommands(IEnumExplorerCommand** commands) override
	{
		*commands = nullptr;
		return E_NOTIMPL;
	}

private:
	// Empty where this command is not offered for `items`
	std::wstring commandLineFor(IShellItemArray* items, const std::wstring& directory) const
	{
		if (directory.empty())
			return {};
		const std::vector<SelectedItem> selection = selectedItems(items);
		if (!ShellMenu::inOneRepository(selection, holdsRepositoryMarker))
			return {};
		return ShellMenu::commandLine(directory + L"\\gg.exe", _command, selection);
	}

	HRESULT launch(IShellItemArray* items) const
	{
		const std::wstring directory = installationDirectory();
		std::wstring line = commandLineFor(items, directory);
		if (line.empty())
			return E_FAIL;

		const std::wstring gg = directory + L"\\gg.exe";
		STARTUPINFOW startup{ .cb = sizeof(STARTUPINFOW) };
		PROCESS_INFORMATION process{};
		// The working directory is the installation's: a GoodGit staying on as the primary instance keeps its own in use,
		// and a selected folder there could not be renamed or deleted
		if (!CreateProcessW(gg.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, directory.c_str(), &startup, &process))
			return HRESULT_FROM_WIN32(GetLastError());

		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
		return S_OK;
	}

	const Command _command;
};

class CommandFactory final : public ComObject<IClassFactory>
{
public:
	explicit CommandFactory(Command command) noexcept : _command{ command } {}

	IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** object) override
	{
		if (!object)
			return E_POINTER;
		*object = nullptr;
		if (outer)
			return CLASS_E_NOAGGREGATION;
		return createObject<ExplorerCommand>(_command, iid, object);
	}

	IFACEMETHODIMP LockServer(BOOL lock) override
	{
		if (lock)
			++moduleReferences;
		else
			--moduleReferences;
		return S_OK;
	}

private:
	const Command _command;
};

} // namespace

// No DisableThreadLibraryCalls: the static CRT needs the thread notifications
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID /*reserved*/)
{
	if (reason == DLL_PROCESS_ATTACH)
		thisModule = module;
	return TRUE;
}

STDAPI DllGetClassObject(REFCLSID classId, REFIID iid, LPVOID* object)
{
	if (!object)
		return E_POINTER;
	*object = nullptr;

	Command command;
	if (classId == CommitCommandId)
		command = Command::Commit;
	else if (classId == HistoryCommandId)
		command = Command::History;
	else
		return CLASS_E_CLASSNOTAVAILABLE;

	return createObject<CommandFactory>(command, iid, object);
}

STDAPI DllCanUnloadNow()
{
	return moduleReferences == 0 ? S_OK : S_FALSE;
}

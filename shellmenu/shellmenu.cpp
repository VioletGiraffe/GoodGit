// The Explorer context menu commands "Commit in GoodGit" and "History in GoodGit": the in-process context menu handler
// installer.iss registers, see doc/repositories.md.
// Runs inside Explorer and inside every process that shows a file dialog:
// - no exception crosses the COM boundary;
// - it starts no thread and no process but the gg.exe beside it.

#include "menucommands.h"

#include <Windows.h>
#include <ShlObj.h> // IContextMenu, IShellExtInit, SHDefExtractIconW
#include <wincodec.h>
#include <wrl/client.h>

#include <atomic>
#include <memory>
#include <new>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

using Microsoft::WRL::ComPtr;
using ShellMenu::Command;
using ShellMenu::SelectedItem;

namespace {

// The handler class installer.iss registers
constexpr CLSID ContextMenuId{ 0x0A9CAB00, 0x91CF, 0x48C2, { 0xB0, 0x01, 0x04, 0x67, 0x5C, 0xC0, 0xC0, 0xB7 } };

// The commands' identifiers, as offsets from the first one QueryContextMenu is given
constexpr UINT CommitOffset = 0;
constexpr UINT HistoryOffset = 1;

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

// The selection Explorer hands a context menu handler: the selected items, or the folder for a click on its background
ComPtr<IShellItemArray> shellItems(PCIDLIST_ABSOLUTE folder, IDataObject* items)
{
	ComPtr<IShellItemArray> array;
	if (items)
	{
		if (FAILED(SHCreateShellItemArrayFromDataObject(items, IID_PPV_ARGS(&array))))
			return nullptr;
		return array;
	}

	ComPtr<IShellItem> item;
	if (!folder || FAILED(SHCreateItemFromIDList(folder, IID_PPV_ARGS(&item))) || FAILED(SHCreateShellItemArrayFromShellItem(item.Get(), IID_PPV_ARGS(&array))))
		return nullptr;
	return array;
}

struct IconDeleter
{
	void operator()(HICON icon) const noexcept { DestroyIcon(icon); }
};
using OwnedIcon = std::unique_ptr<std::remove_pointer_t<HICON>, IconDeleter>;

// gg.exe's icon at the small icon size, as a 32-bit premultiplied bitmap: the form a menu item shows with transparency.
// Null on failure.
HBITMAP menuIconBitmap(const std::wstring& ggPath)
{
	const int size = GetSystemMetrics(SM_CXSMICON);
	HICON extracted = nullptr;
	if (SHDefExtractIconW(ggPath.c_str(), 0, 0, &extracted, nullptr, static_cast<UINT>(size)) != S_OK)
		return nullptr;
	const OwnedIcon icon{ extracted };

	ComPtr<IWICImagingFactory> factory;
	ComPtr<IWICBitmap> bitmap;
	ComPtr<IWICFormatConverter> converter;
	UINT width = 0, height = 0;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
		|| FAILED(factory->CreateBitmapFromHICON(icon.get(), &bitmap))
		|| FAILED(factory->CreateFormatConverter(&converter))
		|| FAILED(converter->Initialize(bitmap.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))
		|| FAILED(converter->GetSize(&width, &height)))
		return nullptr;

	BITMAPINFO info{};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = static_cast<LONG>(width);
	info.bmiHeader.biHeight = -static_cast<LONG>(height); // top-down, as WIC copies the rows
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;

	void* pixels = nullptr;
	const HBITMAP result = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
	if (!result)
		return nullptr;

	const UINT stride = width * 4;
	if (FAILED(converter->CopyPixels(nullptr, stride, stride * height, static_cast<BYTE*>(pixels))))
	{
		DeleteObject(result);
		return nullptr;
	}
	return result;
}

// IUnknown for an object implementing `Interfaces`, created with one reference. Counts in moduleReferences while it lives.
template <typename... Interfaces>
class ComObject : public Interfaces...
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

		// IUnknown is always the first interface's: COM identity is one pointer
		using IdentityInterface = std::tuple_element_t<0, std::tuple<Interfaces...>>;
		if (iid == __uuidof(IUnknown))
			*object = static_cast<IdentityInterface*>(this);
		else if (!(queryAs<Interfaces>(iid, object) || ...))
		{
			*object = nullptr;
			return E_NOINTERFACE;
		}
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
	template <typename Interface>
	bool queryAs(REFIID iid, void** object)
	{
		if (iid != __uuidof(Interface))
			return false;
		*object = static_cast<Interface*>(this);
		return true;
	}

	std::atomic<ULONG> _references{ 1 };
};

// A new `Object`, queried for `iid`
template <typename Object>
HRESULT createObject(REFIID iid, void** object)
{
	auto* const created = new (std::nothrow) Object;
	if (!created)
		return E_OUTOFMEMORY;
	const HRESULT result = created->QueryInterface(iid, object);
	created->Release(); // the reference it was created with: only the caller's, if any, remains
	return result;
}

// Called in the documented order: Initialize with the selection, QueryContextMenu, then InvokeCommand for the chosen command
class ContextMenu final : public ComObject<IContextMenu, IShellExtInit>
{
public:
	~ContextMenu() override
	{
		if (_icon)
			DeleteObject(_icon);
	}

	IFACEMETHODIMP Initialize(PCIDLIST_ABSOLUTE folder, IDataObject* items, HKEY /*progId*/) override
	{
		return guarded([&] {
			_selection = selectedItems(shellItems(folder, items).Get());
			return S_OK;
		});
	}

	IFACEMETHODIMP QueryContextMenu(HMENU menu, UINT position, UINT firstId, UINT lastId, UINT flags) override
	{
		return guarded([&]() -> HRESULT {
			const std::wstring directory = installationDirectory();
			if ((flags & CMF_DEFAULTONLY) || firstId + HistoryOffset > lastId || directory.empty()
				|| !ShellMenu::inOneRepository(_selection, holdsRepositoryMarker))
				return MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, 0);

			const std::wstring gg = directory + L"\\gg.exe";
			const bool historyOffered = !ShellMenu::commandLine(gg, Command::History, _selection).empty();
			if (!_icon)
				_icon = menuIconBitmap(gg);

			insertSeparator(menu, position++);
			insertCommand(menu, position++, firstId + CommitOffset, L"Commit in GoodGit");
			if (historyOffered)
				insertCommand(menu, position++, firstId + HistoryOffset, L"History in GoodGit");
			insertSeparator(menu, position++);

			// The highest offset given out, plus one, whether or not its insertion succeeded: the next handler's identifiers
			// must not collide with an item that did go in
			return MAKE_HRESULT(SEVERITY_SUCCESS, FACILITY_NULL, (historyOffered ? HistoryOffset : CommitOffset) + 1);
		});
	}

	IFACEMETHODIMP InvokeCommand(CMINVOKECOMMANDINFO* invocation) override
	{
		// By identifier only: GetCommandString gives the commands no verb names
		if (!invocation || !IS_INTRESOURCE(invocation->lpVerb))
			return E_INVALIDARG;

		const UINT offset = LOWORD(reinterpret_cast<UINT_PTR>(invocation->lpVerb));
		if (offset != CommitOffset && offset != HistoryOffset)
			return E_INVALIDARG;
		return guarded([&] { return launch(offset == CommitOffset ? Command::Commit : Command::History); });
	}

	IFACEMETHODIMP GetCommandString(UINT_PTR offset, UINT type, UINT* /*reserved*/, CHAR* /*name*/, UINT /*nameSize*/) override
	{
		if (type == GCS_VALIDATEA || type == GCS_VALIDATEW)
			return offset == CommitOffset || offset == HistoryOffset ? S_OK : S_FALSE;
		return E_NOTIMPL;
	}

private:
	static void insertSeparator(HMENU menu, UINT position)
	{
		InsertMenuW(menu, position, MF_BYPOSITION | MF_SEPARATOR, 0, nullptr);
	}

	void insertCommand(HMENU menu, UINT position, UINT id, const wchar_t* title) const
	{
		MENUITEMINFOW item{};
		item.cbSize = sizeof(MENUITEMINFOW);
		item.fMask = MIIM_ID | MIIM_STRING | (_icon ? MIIM_BITMAP : 0u);
		item.wID = id;
		item.dwTypeData = const_cast<wchar_t*>(title);
		item.hbmpItem = _icon;
		InsertMenuItemW(menu, position, TRUE, &item);
	}

	HRESULT launch(Command command) const
	{
		const std::wstring directory = installationDirectory();
		if (directory.empty() || _selection.empty())
			return E_FAIL;

		const std::wstring gg = directory + L"\\gg.exe";
		std::wstring line = ShellMenu::commandLine(gg, command, _selection);
		if (line.empty())
			return E_FAIL;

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

	std::vector<SelectedItem> _selection;
	// The menu items' icon, freed with this handler: Explorer holds the handler while the menu shows, to invoke the chosen command
	HBITMAP _icon = nullptr;
};

class ContextMenuFactory final : public ComObject<IClassFactory>
{
public:
	IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** object) override
	{
		if (!object)
			return E_POINTER;
		*object = nullptr;
		if (outer)
			return CLASS_E_NOAGGREGATION;
		return createObject<ContextMenu>(iid, object);
	}

	IFACEMETHODIMP LockServer(BOOL lock) override
	{
		if (lock)
			++moduleReferences;
		else
			--moduleReferences;
		return S_OK;
	}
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
	if (classId != ContextMenuId)
		return CLASS_E_CLASSNOTAVAILABLE;
	return createObject<ContextMenuFactory>(iid, object);
}

STDAPI DllCanUnloadNow()
{
	return moduleReferences == 0 ? S_OK : S_FALSE;
}

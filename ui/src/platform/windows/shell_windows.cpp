#include "platform/shell.h"

#include "platform/windows/win_util.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <stdexcept>

namespace shard::ui::platform {

namespace {

using Microsoft::WRL::ComPtr;

void check(HRESULT hr, const char* what)
{
  if (FAILED(hr))
    throw std::runtime_error(std::string(what) + ": " + windowsError(static_cast<DWORD>(hr)));
}

// Shell objects want a single-threaded apartment; callers are plain workers.
class Apartment {
public:
  Apartment() : ok_(SUCCEEDED(OleInitialize(nullptr))) {}
  ~Apartment()
  {
    if (ok_)
      OleUninitialize();
  }
  Apartment(const Apartment&) = delete;
  Apartment& operator=(const Apartment&) = delete;

private:
  bool ok_;
};

struct ItemIdList {
  PIDLIST_ABSOLUTE id = nullptr;
  explicit ItemIdList(const std::string& path)
  {
    check(SHParseDisplayName(widen(path).c_str(), nullptr, &id, 0, nullptr), "The file was not found");
  }
  ~ItemIdList() { CoTaskMemFree(id); }
  ItemIdList(const ItemIdList&) = delete;
  ItemIdList& operator=(const ItemIdList&) = delete;
};

std::string pathOf(IShellItem* item)
{
  PWSTR text = nullptr;
  check(item->GetDisplayName(SIGDN_FILESYSPATH, &text), "This place is not a folder on a drive");
  std::string path = narrow(text);
  CoTaskMemFree(text);
  return path;
}

// Puts data on the clipboard. It needs a window as its owner.
class Clipboard {
public:
  Clipboard() : owner_(CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr))
  {
    // Another program may be using it for a moment.
    for (int attempt = 0; !(open_ = OpenClipboard(owner_) != FALSE) && attempt < 20; ++attempt)
      Sleep(25);
    if (!open_) {
      DestroyWindow(owner_);
      throw std::runtime_error("The clipboard is in use by another program");
    }
    EmptyClipboard();
  }
  ~Clipboard()
  {
    CloseClipboard();
    DestroyWindow(owner_);
  }
  Clipboard(const Clipboard&) = delete;
  Clipboard& operator=(const Clipboard&) = delete;

  void put(UINT format, const void* data, size_t bytes)
  {
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (void* target = memory ? GlobalLock(memory) : nullptr) {
      std::memcpy(target, data, bytes);
      GlobalUnlock(memory);
      if (SetClipboardData(format, memory))
        return; // the clipboard owns it now
    }
    if (memory)
      GlobalFree(memory);
    throw std::runtime_error("The clipboard did not take the data");
  }

private:
  HWND owner_;
  bool open_ = false;
};

HBITMAP toBitmap(const media::Image& image)
{
  BITMAPINFO info{};
  info.bmiHeader = {sizeof(BITMAPINFOHEADER), image.width, -image.height, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
  void* pixels = nullptr;
  const HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
  if (bitmap)
    std::memcpy(pixels, image.bgra.data(), image.bgra.size());
  return bitmap;
}

class WindowsShell final : public Shell {
public:
  void setOwner(void* nativeWindow) override { owner_ = static_cast<HWND>(nativeWindow); }

  std::optional<std::string> pick(const PickRequest& request) override
  {
    const Apartment apartment;
    const bool save = request.kind == PickRequest::Kind::SaveFile;
    ComPtr<IFileDialog> dialog;
    check(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                           IID_PPV_ARGS(&dialog)),
          "The file dialog could not be opened");
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    options |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
    if (request.kind == PickRequest::Kind::Folder)
      options |= FOS_PICKFOLDERS;
    dialog->SetOptions(options);
    if (!request.title.empty())
      dialog->SetTitle(widen(request.title).c_str());
    if (!request.button.empty())
      dialog->SetOkButtonLabel(widen(request.button).c_str());
    if (!request.fileName.empty())
      dialog->SetFileName(widen(request.fileName).c_str());
    ComPtr<IShellItem> start;
    if (!request.folder.empty() &&
        SUCCEEDED(SHCreateItemFromParsingName(widen(request.folder).c_str(), nullptr, IID_PPV_ARGS(&start))))
      dialog->SetFolder(start.Get());

    std::vector<std::pair<std::wstring, std::wstring>> filters;
    for (const auto& filter : request.filters) {
      std::wstring pattern;
      for (const auto& extension : filter.extensions)
        pattern += (pattern.empty() ? L"*." : L";*.") + widen(extension);
      filters.emplace_back(widen(filter.name), pattern.empty() ? L"*.*" : pattern);
    }
    std::vector<COMDLG_FILTERSPEC> specs;
    for (const auto& [name, pattern] : filters)
      specs.push_back({name.c_str(), pattern.c_str()});
    if (!specs.empty())
      dialog->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
    if (save && !request.filters.empty() && !request.filters[0].extensions.empty())
      dialog->SetDefaultExtension(widen(request.filters[0].extensions[0]).c_str());

    dialogThread_ = GetCurrentThreadId();
    const HRESULT shown = dialog->Show(IsWindow(owner_) ? owner_.load() : nullptr);
    dialogThread_ = 0;
    if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED))
      return std::nullopt;
    check(shown, "The file dialog could not be opened");
    ComPtr<IShellItem> chosen;
    check(dialog->GetResult(&chosen), "Nothing was chosen");
    return pathOf(chosen.Get());
  }

  void cancelPick() override
  {
    if (const DWORD thread = dialogThread_)
      EnumThreadWindows(
          thread,
          [](HWND window, LPARAM) -> BOOL {
            PostMessageW(window, WM_COMMAND, IDCANCEL, 0);
            return TRUE;
          },
          0);
  }

  void reveal(const std::string& path) override
  {
    const Apartment apartment;
    const ItemIdList item(path);
    check(SHOpenFolderAndSelectItems(item.id, 0, nullptr, 0), "The folder could not be opened");
  }

  void openPath(const std::string& path) override { open(widen(path)); }

  void openUrl(const std::string& url) override
  {
    // Anything else could start a program.
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0)
      throw std::runtime_error("Only web addresses can be opened");
    open(widen(url));
  }

  void recycle(const std::string& path) override
  {
    const Apartment apartment;
    ComPtr<IFileOperation> operation;
    check(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation)), "The file was not deleted");
    ComPtr<IShellItem> item;
    check(SHCreateItemFromParsingName(widen(path).c_str(), nullptr, IID_PPV_ARGS(&item)), "The file was not found");
    check(operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NO_UI | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE),
          "The file was not deleted");
    check(operation->DeleteItem(item.Get(), nullptr), "The file was not deleted");
    check(operation->PerformOperations(), "The file was not deleted");
    BOOL aborted = FALSE;
    operation->GetAnyOperationsAborted(&aborted);
    if (aborted || GetFileAttributesW(widen(path).c_str()) != INVALID_FILE_ATTRIBUTES)
      throw std::runtime_error("The file was not deleted: another program may be using it");
  }

  void copyText(const std::string& text) override
  {
    const std::wstring wide = widen(text);
    Clipboard().put(CF_UNICODETEXT, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
  }

  void copyFile(const std::string& path) override
  {
    const std::wstring wide = widen(path);
    if (GetFileAttributesW(wide.c_str()) == INVALID_FILE_ATTRIBUTES)
      throw std::runtime_error("The file was not found");
    std::vector<std::byte> data(sizeof(DROPFILES) + (wide.size() + 2) * sizeof(wchar_t)); // ends with two zeros
    DROPFILES header{};
    header.pFiles = sizeof(DROPFILES);
    header.fWide = TRUE;
    std::memcpy(data.data(), &header, sizeof(header));
    std::memcpy(data.data() + sizeof(header), wide.c_str(), wide.size() * sizeof(wchar_t));
    const DWORD effect = DROPEFFECT_COPY; // pasting must not move the clip away
    Clipboard clipboard;
    clipboard.put(CF_HDROP, data.data(), data.size());
    clipboard.put(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT), &effect, sizeof(effect));
  }

  bool drag(const std::string& path, const media::Image& image) override
  {
    const Apartment apartment;
    const ItemIdList item(path);
    ComPtr<IShellFolder> folder;
    PCUITEMID_CHILD child = nullptr;
    check(SHBindToParent(item.id, IID_PPV_ARGS(&folder), &child), "The file was not found");
    ComPtr<IDataObject> data;
    check(folder->GetUIObjectOf(nullptr, 1, &child, IID_IDataObject, nullptr,
                                reinterpret_cast<void**>(data.GetAddressOf())),
          "The file cannot be dragged");
    ComPtr<IDragSourceHelper> helper;
    if (image.width > 0 &&
        SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper)))) {
      SHDRAGIMAGE picture{};
      picture.sizeDragImage = {image.width, image.height};
      picture.ptOffset = {image.width / 2, image.height / 2};
      picture.hbmpDragImage = toBitmap(image);
      picture.crColorKey = CLR_NONE;
      if (FAILED(helper->InitializeFromBitmap(&picture, data.Get())))
        DeleteObject(picture.hbmpDragImage); // otherwise the helper owns it
    }
    DWORD effect = DROPEFFECT_NONE;
    // Copy only: dropping a clip somewhere must not take it out of the library.
    return SUCCEEDED(SHDoDragDrop(owner_, data.Get(), nullptr, DROPEFFECT_COPY, &effect));
  }

private:
  void open(const std::wstring& target)
  {
    const Apartment apartment;
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    info.lpVerb = L"open";
    info.lpFile = target.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info))
      throw std::runtime_error("It could not be opened: " + windowsError(GetLastError()));
  }

  std::atomic<HWND> owner_{nullptr};
  std::atomic<DWORD> dialogThread_{0};
};

} // namespace

std::unique_ptr<Shell> createShell()
{
  return std::make_unique<WindowsShell>();
}

} // namespace shard::ui::platform

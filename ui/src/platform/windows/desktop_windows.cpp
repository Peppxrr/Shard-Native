#include "platform/desktop.h"

#include "platform/threads.h"
#include "platform/tray_menu.h"
#include "platform/windows/win_util.h"

#include <powrprof.h>
#include <shellapi.h>
#include <shellscalingapi.h>

#include <future>
#include <mutex>
#include <thread>

namespace shard::ui::platform {

namespace {

constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kUpdate = WM_APP + 2;
constexpr UINT kNotify = WM_APP + 3;
constexpr UINT kIconId = 1;

class WindowsDesktop final : public Desktop {
public:
  explicit WindowsDesktop(DesktopOptions options) : options_(std::move(options))
  {
    std::promise<void> ready;
    auto created = ready.get_future();
    thread_ = std::thread([this, &ready] { run(ready); });
    created.wait();
  }

  ~WindowsDesktop() override
  {
    PostMessageW(window_, WM_CLOSE, 0, 0);
    thread_.join();
  }

  void notify(const std::string& title, const std::string& text) override
  {
    {
      const std::lock_guard lock(mutex_);
      title_ = title;
      text_ = text;
    }
    PostMessageW(window_, kNotify, 0, 0);
  }

  void setRecording(bool recording) override
  {
    const std::lock_guard lock(mutex_);
    recording_ = recording;
  }

  void setBusyReason(const std::string& reason) override
  {
    {
      const std::lock_guard lock(mutex_);
      busy_ = reason;
    }
    PostMessageW(window_, kUpdate, 0, 0);
  }

private:
  void run(std::promise<void>& ready)
  {
    setThreadName("desktop shell");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSEXW type{sizeof(type)};
    type.lpfnWndProc = [](HWND window, UINT message, WPARAM w, LPARAM l) -> LRESULT {
      auto* self = reinterpret_cast<WindowsDesktop*>(GetWindowLongPtrW(window, GWLP_USERDATA));
      return self ? self->handle(window, message, w, l) : DefWindowProcW(window, message, w, l);
    };
    type.hInstance = module;
    type.lpszClassName = L"ShardDesktop";
    RegisterClassExW(&type);
    // A real, never shown window: message-only windows hear neither the taskbar
    // restarting nor the session ending.
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, type.lpszClassName, L"Shard", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, module,
                              nullptr);
    SetWindowLongPtrW(window_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    const HPOWERNOTIFY power = RegisterSuspendResumeNotification(window_, DEVICE_NOTIFY_WINDOW_HANDLE);
    addIcon();
    ready.set_value();

    for (MSG message; GetMessageW(&message, nullptr, 0, 0) > 0;) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (power)
      UnregisterSuspendResumeNotification(power);
    if (icon_)
      DestroyIcon(icon_);
  }

  NOTIFYICONDATAW base() const
  {
    NOTIFYICONDATAW data{sizeof(data)};
    data.hWnd = window_;
    data.uID = kIconId;
    return data;
  }

  // Again after the taskbar has restarted, and after a change of scaling.
  void addIcon()
  {
    UINT dpi = 96, dpiY = 96;
    GetDpiForMonitor(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), MDT_EFFECTIVE_DPI, &dpi, &dpiY);
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    if (const HICON icon = static_cast<HICON>(
            LoadImageW(nullptr, widen(options_.icon).c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE))) {
      if (icon_)
        DestroyIcon(icon_);
      icon_ = icon;
    }
    NOTIFYICONDATAW data = base();
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = kTrayMessage;
    data.hIcon = icon_ ? icon_ : LoadIconW(nullptr, IDI_APPLICATION);
    wcsncpy_s(data.szTip, widen(options_.tooltip).c_str(), _TRUNCATE);
    if (!Shell_NotifyIconW(NIM_MODIFY, &data))
      Shell_NotifyIconW(NIM_ADD, &data);
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
  }

  void showMenu(POINT at)
  {
    bool recording;
    {
      const std::lock_guard lock(mutex_);
      recording = recording_;
    }
    const HMENU menu = CreatePopupMenu();
    for (const TrayItem& item : trayMenu(recording))
      AppendMenuW(menu, item.label ? MF_STRING : MF_SEPARATOR, static_cast<UINT_PTR>(item.id),
                  item.label ? widen(item.label).c_str() : nullptr);
    SetMenuDefaultItem(menu, 0, TRUE); // what a click on the icon does
    // Without this a click elsewhere would not close the menu.
    SetForegroundWindow(window_);
    const int chosen = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, at.x, at.y, window_, nullptr);
    PostMessageW(window_, WM_NULL, 0, 0);
    DestroyMenu(menu);
    runTrayItem(chosen, options_);
  }

  LRESULT handle(HWND window, UINT message, WPARAM w, LPARAM l)
  {
    switch (message) {
    case kTrayMessage:
      switch (LOWORD(l)) {
      case NIN_SELECT:
      case NIN_KEYSELECT:
      case NIN_BALLOONUSERCLICK:
        options_.open();
        break;
      case WM_CONTEXTMENU:
        showMenu({static_cast<short>(LOWORD(w)), static_cast<short>(HIWORD(w))});
        break;
      }
      return 0;
    case kNotify: {
      NOTIFYICONDATAW data = base();
      data.uFlags = NIF_INFO;
      // Quiet: the clip has a sound of its own. Not kept for later either, a
      // saved clip is no news an hour on.
      data.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
      const std::lock_guard lock(mutex_);
      wcsncpy_s(data.szInfoTitle, widen(title_).c_str(), _TRUNCATE);
      wcsncpy_s(data.szInfo, widen(text_).c_str(), _TRUNCATE);
      Shell_NotifyIconW(NIM_MODIFY, &data);
      return 0;
    }
    case kUpdate: {
      const std::lock_guard lock(mutex_);
      if (busy_.empty())
        ShutdownBlockReasonDestroy(window);
      else
        ShutdownBlockReasonCreate(window, widen(busy_).c_str());
      return 0;
    }
    case WM_DPICHANGED:
    case WM_DISPLAYCHANGE:
      addIcon();
      return 0;
    case WM_POWERBROADCAST:
      if (w == PBT_APMRESUMEAUTOMATIC)
        options_.resumed();
      return TRUE;
    case WM_QUERYENDSESSION:
      return TRUE; // the work is done in WM_ENDSESSION, when the end is certain
    case WM_ENDSESSION:
      if (w)
        options_.sessionEnding();
      return 0;
    case WM_CLOSE: {
      NOTIFYICONDATAW data = base();
      Shell_NotifyIconW(NIM_DELETE, &data);
      DestroyWindow(window);
      return 0;
    }
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    }
    if (message == taskbarCreated_ && taskbarCreated_) {
      addIcon();
      return 0;
    }
    return DefWindowProcW(window, message, w, l);
  }

  const DesktopOptions options_;
  HWND window_ = nullptr;
  HICON icon_ = nullptr;
  UINT taskbarCreated_ = 0;
  std::mutex mutex_;
  std::string title_, text_, busy_;
  bool recording_ = false;
  std::thread thread_;
};

} // namespace

std::unique_ptr<Desktop> createDesktop(DesktopOptions options)
{
  return std::make_unique<WindowsDesktop>(std::move(options));
}

} // namespace shard::ui::platform

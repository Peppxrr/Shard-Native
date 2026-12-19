#include "platform/startup_notice.h"

#include "platform/windows/win_util.h"

#include <dwmapi.h>

#include <algorithm>

namespace shard::ui::platform {

namespace {

constexpr const wchar_t* kClass = L"ShardStartupNotice";
constexpr int kWidth = 340, kHeight = 92; // dp
constexpr ULONGLONG kAppearsAfterMs = 500, kFrameMs = 33, kSweepMs = 1600;
// The Default theme: --bg-1, --bg-4, --fg, --accent.
constexpr COLORREF kBack = RGB(0x15, 0x16, 0x17), kTrack = RGB(0x30, 0x33, 0x36), kText = RGB(0xec, 0xed, 0xee),
                   kBar = RGB(0x3a, 0x6f, 0xe8);

void fill(HDC dc, const RECT& area, COLORREF colour)
{
  SetDCBrushColor(dc, colour);
  FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

} // namespace

struct StartupNotice::Impl {
  std::wstring title, text;
  ULONGLONG started = GetTickCount64(), drawn = 0;
  HWND window = nullptr;
  HFONT font = nullptr;
  HICON icon = nullptr;
  UINT dpi = 96;

  ~Impl()
  {
    if (window)
      DestroyWindow(window);
    if (font)
      DeleteObject(font);
    if (icon)
      DestroyIcon(icon);
  }

  int px(int dp) const { return MulDiv(dp, static_cast<int>(dpi), 96); }

  static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wide, LPARAM data)
  {
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_PAINT && self)
      return self->paint(), 0;
    if (message == WM_CLOSE) // it goes when the work is done
      return 0;
    return DefWindowProcW(window, message, wide, data);
  }

  void open()
  {
    WNDCLASSW type{};
    type.lpfnWndProc = procedure;
    type.hInstance = GetModuleHandleW(nullptr);
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32514)); // IDC_WAIT
    type.lpszClassName = kClass;
    RegisterClassW(&type);

    POINT pointer{};
    GetCursorPos(&pointer);
    MONITORINFO monitor{};
    monitor.cbSize = sizeof monitor;
    GetMonitorInfoW(MonitorFromPoint(pointer, MONITOR_DEFAULTTOPRIMARY), &monitor);
    // Made on that monitor first, because only then its scale is known.
    window = CreateWindowExW(WS_EX_APPWINDOW, kClass, title.c_str(), WS_POPUP, monitor.rcWork.left, monitor.rcWork.top, 1, 1,
                             nullptr, nullptr, type.hInstance, nullptr);
    if (!window)
      return;
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    dpi = GetDpiForWindow(window);
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof metrics;
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi))
      font = CreateFontIndirectW(&metrics.lfMessageFont);
    wchar_t program[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, program, MAX_PATH);
    if (PrivateExtractIconsW(program, 0, px(24), px(24), &icon, nullptr, 1, 0) != 1)
      icon = nullptr;
    const DWM_WINDOW_CORNER_PREFERENCE round = DWMWCP_ROUND; // Windows 11
    DwmSetWindowAttribute(window, DWMWA_WINDOW_CORNER_PREFERENCE, &round, sizeof round);
    const int width = px(kWidth), height = px(kHeight);
    SetWindowPos(window, nullptr, (monitor.rcWork.left + monitor.rcWork.right - width) / 2,
                 (monitor.rcWork.top + monitor.rcWork.bottom - height) / 2, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }

  void paint()
  {
    PAINTSTRUCT job{};
    const HDC screen = BeginPaint(window, &job);
    RECT all{};
    GetClientRect(window, &all);
    const HDC dc = CreateCompatibleDC(screen);
    const HBITMAP bitmap = CreateCompatibleBitmap(screen, all.right, all.bottom);
    const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    const HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    fill(dc, all, kBack);

    const int edge = px(20);
    int left = edge;
    if (icon) {
      DrawIconEx(dc, left, px(20), icon, px(24), px(24), 0, nullptr, DI_NORMAL);
      left += px(24 + 12);
    }
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, kText);
    RECT line{left, px(20), all.right - edge, px(44)};
    DrawTextW(dc, text.c_str(), -1, &line, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

    const RECT track{edge, px(62), all.right - edge, px(65)};
    fill(dc, track, kTrack);
    const int room = track.right - track.left, length = room / 3;
    const int head = static_cast<int>((GetTickCount64() - started) % kSweepMs * static_cast<ULONGLONG>(room + length) / kSweepMs);
    fill(dc, {std::max(track.left, track.left + head - length), track.top, std::min(track.right, track.left + head), track.bottom}, kBar);

    BitBlt(screen, 0, 0, all.right, all.bottom, dc, 0, 0, SRCCOPY);
    if (oldFont)
      SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window, &job);
  }
};

StartupNotice::StartupNotice() = default;
StartupNotice::~StartupNotice() = default;

void StartupNotice::show(const std::string& title)
{
  impl_ = std::make_unique<Impl>();
  impl_->title = widen(title);
}

void StartupNotice::setText(const std::string& text)
{
  if (!impl_)
    return;
  impl_->text = widen(text);
  if (impl_->window)
    InvalidateRect(impl_->window, nullptr, FALSE);
}

void StartupNotice::pump()
{
  if (!impl_)
    return;
  const ULONGLONG now = GetTickCount64();
  if (!impl_->window && now - impl_->started >= kAppearsAfterMs)
    impl_->open();
  if (!impl_->window)
    return;
  if (now - impl_->drawn >= kFrameMs) {
    impl_->drawn = now;
    InvalidateRect(impl_->window, nullptr, FALSE);
  }
  MSG message;
  while (PeekMessageW(&message, impl_->window, 0, 0, PM_REMOVE)) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
}

} // namespace shard::ui::platform

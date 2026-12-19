#include "platform/placement.h"
#include "platform/window.h"

#include <SDL3/SDL.h>

#include <windows.h>
#include <windowsx.h>

#include <dwmapi.h>
#include <imm.h>
#include <shellapi.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace shard::ui {

namespace {

constexpr wchar_t kProperty[] = L"ShardWindow";
constexpr UINT_PTR kModalTimer = 0x5348;
// Newer than the oldest SDK this has to build with.
constexpr DWORD kDarkMode = 20, kCornerPreference = 33;
constexpr int kCornerRound = 2;

RECT workArea(HMONITOR monitor)
{
  MONITORINFO info = {sizeof info, {}, {}, 0};
  GetMonitorInfoW(monitor, &info);
  return info.rcWork;
}

SDL_Rect toRect(const RECT& r) { return {r.left, r.top, r.right - r.left, r.bottom - r.top}; }

std::vector<DisplayArea> displays()
{
  std::vector<DisplayArea> out;
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, RECT*, LPARAM to) -> BOOL {
    UINT x = 96, y = 96;
    GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
    reinterpret_cast<std::vector<DisplayArea>*>(to)->push_back({toRect(workArea(monitor)), static_cast<float>(x) / 96.f});
    return TRUE;
  }, reinterpret_cast<LPARAM>(&out));
  return out;
}

// Half or a quarter of a monitor, by Win+Arrow or the snap layouts. No header
// has this function.
bool isSnapped(HWND window)
{
  static const auto arranged = reinterpret_cast<BOOL(WINAPI*)(HWND)>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "IsWindowArranged")));
  return arranged && arranged(window);
}

class WindowsWindow final : public Window {
public:
  WindowsWindow(const WindowOptions& options, WindowClient& client) : options_(options), client_(client) {}

  ~WindowsWindow() override
  {
    if (hwnd_) {
      SetWindowLongPtrW(hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(sdlProc_));
      RemovePropW(hwnd_, kProperty);
    }
    if (window_)
      SDL_DestroyWindow(window_);
    if (brush_)
      DeleteObject(brush_);
  }

  bool open(std::string& error)
  {
    window_ = SDL_CreateWindow(options_.title.c_str(), options_.width, options_.height, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | (options_.opengl ? SDL_WINDOW_OPENGL : 0));
    if (window_)
      hwnd_ = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd_) {
      error = SDL_GetError();
      return false;
    }
    setBackground(options_.background);
    dpi_ = GetDpiForWindow(hwnd_);
    SetPropW(hwnd_, kProperty, this);
    sdlProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WindowsWindow::proc)));
    DwmSetWindowAttribute(hwnd_, kCornerPreference, &kCornerRound, sizeof kCornerRound);
    // Applies the frame without a caption before anything measures the window.
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    // Input methods are on for every new window. SDL looks at them once, with
    // the first text input, and must find them that way.
    SDL_StartTextInput(window_);
    setTextInput(false);
    place();
    readSize();
    monitor_ = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    ready_ = true;
    return true;
  }

  SDL_Window* sdl() const override { return window_; }
  void* renderTarget() const override { return hwnd_; }
  int width() const override { return width_; }
  int height() const override { return height_; }
  float scale() const override { return static_cast<float>(dpi_) / 96.f; }
  const WindowState& state() const override { return state_; }
  bool systemFrame() const override { return options_.systemFrame; }
  void update() override {} // the window procedure hears everything at once

  // SDL switches the input method on and off only in the first window.
  void setTextInput(bool on) override
  {
    if (on == SDL_TextInputActive(window_))
      return;
    if (on) {
      SDL_StartTextInput(window_);
      ImmAssociateContextEx(hwnd_, nullptr, IACE_DEFAULT);
      return;
    }
    if (const HIMC context = ImmGetContext(hwnd_)) {
      ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
      ImmReleaseContext(hwnd_, context);
    }
    SDL_StopTextInput(window_);
    ImmAssociateContext(hwnd_, nullptr);
  }

  void show(bool activate) override
  {
    if (IsIconic(hwnd_)) {
      ShowWindow(hwnd_, activate ? SW_RESTORE : SW_SHOWNOACTIVATE);
    } else if (!IsWindowVisible(hwnd_)) {
      // Cloaked windows exist for the system but are not composed.
      BOOL cloak = TRUE;
      DwmSetWindowAttribute(hwnd_, DWMWA_CLOAK, &cloak, sizeof cloak);
      keepOnScreen();
      // Shown behind SDL's back, the window would be "restored" by it: neither
      // maximised nor snapped any more.
      startMaximized_ ? SDL_MaximizeWindow(window_) : SDL_RestoreWindow(window_);
      SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, activate ? "1" : "0");
      SDL_ShowWindow(window_);
      startMaximized_ = false;
      client_.windowResized(width_, height_, scale());
      cloak = FALSE;
      DwmSetWindowAttribute(hwnd_, DWMWA_CLOAK, &cloak, sizeof cloak);
    }
    if (activate)
      SetForegroundWindow(hwnd_);
  }

  void hide() override
  {
    savePlacement();
    startMaximized_ = IsZoomed(hwnd_) && !state_.fullscreen;
    ShowWindow(hwnd_, SW_HIDE);
  }

  void minimize() override { ShowWindow(hwnd_, SW_MINIMIZE); }
  void toggleMaximize() override { ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE); }

  void setFullscreen(bool on) override
  {
    if (on == state_.fullscreen)
      return;
    const LONG_PTR style = GetWindowLongPtrW(hwnd_, GWL_STYLE);
    if (on) {
      beforeFullscreen_.length = sizeof beforeFullscreen_;
      GetWindowPlacement(hwnd_, &beforeFullscreen_);
      GetWindowRect(hwnd_, &rectBeforeFullscreen_);
      snappedBeforeFullscreen_ = isSnapped(hwnd_);
      state_.fullscreen = true;
      SetWindowLongPtrW(hwnd_, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_CAPTION | WS_THICKFRAME));
      coverMonitor();
    } else {
      state_.fullscreen = false;
      SetWindowLongPtrW(hwnd_, GWL_STYLE, style | WS_CAPTION | WS_THICKFRAME);
      WINDOWPLACEMENT p = beforeFullscreen_;
      if (!IsWindowVisible(hwnd_)) {
        startMaximized_ = p.showCmd == SW_SHOWMAXIMIZED;
        p.showCmd = SW_HIDE; // any other command would bring it back from the tray
      }
      SetWindowPlacement(hwnd_, &p);
      // The placement of a snapped window is where it was before snapping.
      const RECT& r = rectBeforeFullscreen_;
      const bool normal = p.showCmd == SW_SHOWNORMAL && MonitorFromRect(&r, MONITOR_DEFAULTTONULL);
      SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                   SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOOWNERZORDER | (normal ? 0 : SWP_NOMOVE | SWP_NOSIZE));
    }
    client_.windowStateChanged(state_);
  }

  void setBackground(Rml::Colourb color) override
  {
    if (brush_)
      DeleteObject(brush_);
    brush_ = CreateSolidBrush(RGB(color.red, color.green, color.blue));
    // Also picks the colour of the window's outline.
    const BOOL dark = color.red * 299 + color.green * 587 + color.blue * 114 < 128000;
    DwmSetWindowAttribute(hwnd_, kDarkMode, &dark, sizeof dark);
  }

  void savePlacement() override
  {
    if (options_.placementFile.empty())
      return;
    WINDOWPLACEMENT p = {};
    p.length = sizeof p;
    if (state_.fullscreen)
      p = beforeFullscreen_;
    else if (!GetWindowPlacement(hwnd_, &p))
      return;
    Placement out;
    out.normal = toRect(p.rcNormalPosition);
    out.maximized = p.showCmd == SW_SHOWMAXIMIZED || startMaximized_ || (p.showCmd == SW_SHOWMINIMIZED && (p.flags & WPF_RESTORETOMAXIMIZED));
    RECT r = rectBeforeFullscreen_;
    if (state_.fullscreen ? snappedBeforeFullscreen_ : isSnapped(hwnd_) && !IsIconic(hwnd_) && GetWindowRect(hwnd_, &r))
      out.snapped = toRect(r);
    if (const auto all = displays(); !all.empty())
      out.scale = displayOf(out.normal, all).scale;
    writePlacement(options_.placementFile, out);
  }

private:
  static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM w, LPARAM l)
  {
    auto* self = static_cast<WindowsWindow*>(GetPropW(hwnd, kProperty));
    return self ? self->handle(message, w, l) : DefWindowProcW(hwnd, message, w, l);
  }

  LRESULT forward(UINT message, WPARAM w, LPARAM l) { return CallWindowProcW(sdlProc_, hwnd_, message, w, l); }

  int frameThickness() const
  {
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi_) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi_);
  }

  int captionHeight() const { return options_.systemFrame ? GetSystemMetricsForDpi(SM_CYCAPTION, dpi_) + frameThickness() : 0; }

  void coverMonitor()
  {
    MONITORINFO info = {sizeof info, {}, {}, 0};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &info);
    const RECT& r = info.rcMonitor;
    SetWindowPos(hwnd_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
  }

  void readSize()
  {
    RECT r;
    GetClientRect(hwnd_, &r);
    if (r.right > 0 && r.bottom > 0) {
      width_ = r.right;
      height_ = r.bottom;
    }
  }

  void place()
  {
    const auto saved = readPlacement(options_.placementFile);
    if (!saved) {
      POINT cursor = {};
      GetCursorPos(&cursor);
      const RECT work = workArea(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY));
      // Moving first gives the window the scale of the monitor it starts on.
      SetWindowPos(hwnd_, nullptr, work.left, work.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
      const int areaWidth = work.right - work.left, areaHeight = work.bottom - work.top;
      const int w = std::min(static_cast<int>(static_cast<float>(options_.width) * scale()), areaWidth * 94 / 100);
      const int h = std::min(static_cast<int>(static_cast<float>(options_.height) * scale()) + captionHeight(), areaHeight * 94 / 100);
      const int x = work.left + (areaWidth - w) / 2, y = work.top + (areaHeight - h) / 2;
      SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
      return;
    }
    const Placement fitted = fitPlacement(*saved, displays());
    startMaximized_ = fitted.maximized;
    apply(fitted);
  }

  // For a window that is not visible.
  void apply(const Placement& placement)
  {
    const SDL_Rect& r = placement.normal;
    WINDOWPLACEMENT p = {};
    p.length = sizeof p;
    p.showCmd = SW_HIDE;
    p.rcNormalPosition = {r.x, r.y, r.x + r.w, r.y + r.h};
    // A change of monitor scales the window, so the size has to come last.
    SetWindowPos(hwnd_, nullptr, r.x, r.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPlacement(hwnd_, &p);
    if (const UINT dpi = GetDpiForWindow(hwnd_); dpi != dpi_) {
      dpi_ = dpi;
      SetWindowPlacement(hwnd_, &p);
    }
    if (const auto& s = placement.snapped; s && !placement.maximized)
      SetWindowPos(hwnd_, nullptr, s->x, s->y, s->w, s->h, SWP_NOZORDER | SWP_NOACTIVATE);
  }

  // The monitor can go while the window is in the tray, where the system does
  // not move it.
  void keepOnScreen()
  {
    RECT r;
    GetWindowRect(hwnd_, &r);
    if (MonitorFromRect(&r, MONITOR_DEFAULTTONULL))
      return;
    if (state_.fullscreen)
      return coverMonitor();
    Placement p;
    p.normal = toRect(r);
    p.scale = scale();
    if (IsZoomed(hwnd_)) {
      WINDOWPLACEMENT placement = {};
      placement.length = sizeof placement;
      GetWindowPlacement(hwnd_, &placement);
      p.normal = toRect(placement.rcNormalPosition);
      // show() maximises it again, then on the new monitor.
      SetWindowLongPtrW(hwnd_, GWL_STYLE, GetWindowLongPtrW(hwnd_, GWL_STYLE) & ~static_cast<LONG_PTR>(WS_MAXIMIZE));
    }
    apply(fitPlacement(p, displays()));
  }

  void updateState()
  {
    WindowState next = state_;
    next.minimized = IsWindowVisible(hwnd_) && IsIconic(hwnd_);
    next.visible = IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
    next.maximized = IsZoomed(hwnd_);
    if (next.visible == state_.visible && next.minimized == state_.minimized && next.maximized == state_.maximized)
      return;
    state_ = next;
    client_.windowStateChanged(state_);
  }

  // Size or scale may have changed; tells the page at most once per change.
  void positionChanged()
  {
    if (!ready_)
      return;
    updateState();
    if (IsIconic(hwnd_))
      return;
    if (const HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST); monitor != monitor_) {
      monitor_ = monitor;
      client_.displayChanged();
      if (state_.fullscreen)
        return coverMonitor(); // moved by the system, with Win+Shift+Arrow; comes back here
    }
    const int oldWidth = width_, oldHeight = height_;
    readSize();
    if (width_ != oldWidth || height_ != oldHeight || drawnDpi_ != dpi_) {
      drawnDpi_ = dpi_;
      client_.windowResized(width_, height_, scale());
    } else if (modal_) {
      client_.modalTick();
    }
  }

  LRESULT hitTest(LPARAM l)
  {
    const LRESULT frame = DefWindowProcW(hwnd_, WM_NCHITTEST, 0, l);
    if (frame != HTCLIENT || state_.fullscreen || options_.systemFrame)
      return frame;
    POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    ScreenToClient(hwnd_, &p);
    const WindowArea area = client_.areaAt(p.x, p.y);
    if (!IsZoomed(hwnd_)) {
      // The upper border lies inside the page. Controls keep most of it.
      const int border = area == WindowArea::Drag ? frameThickness() : frameThickness() / 2;
      const int corner = frameThickness() * 2;
      if (p.y < border)
        return p.x < corner ? HTTOPLEFT : p.x >= width_ - corner ? HTTOPRIGHT : HTTOP;
    }
    switch (area) {
    case WindowArea::Drag: return HTCAPTION;
    case WindowArea::MaximizeButton: return HTMAXBUTTON;
    case WindowArea::Client: break;
    }
    return HTCLIENT;
  }

  LRESULT calcSize(WPARAM w, LPARAM l)
  {
    if (!w)
      return DefWindowProcW(hwnd_, WM_NCCALCSIZE, w, l);
    RECT& rect = reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0];
    if (state_.fullscreen)
      return 0;
    if (options_.systemFrame)
      return DefWindowProcW(hwnd_, WM_NCCALCSIZE, w, l);
    // Keep the system's frame on three sides: it holds the shadow and the
    // invisible resize borders. Only the caption goes.
    const LONG top = rect.top;
    const LRESULT result = DefWindowProcW(hwnd_, WM_NCCALCSIZE, w, l);
    rect.top = top;
    if (IsZoomed(hwnd_)) {
      // A maximised window hangs over the edges of the screen by its frame.
      rect.top += frameThickness();
      // An auto-hidden taskbar only comes back if one pixel is left for it.
      APPBARDATA bar = {};
      bar.cbSize = sizeof bar;
      if (SHAppBarMessage(ABM_GETSTATE, &bar) & ABS_AUTOHIDE) {
        MONITORINFO info = {sizeof info, {}, {}, 0};
        GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &info);
        for (const UINT edge : {ABE_BOTTOM, ABE_TOP, ABE_LEFT, ABE_RIGHT}) {
          bar.uEdge = edge;
          bar.rc = info.rcMonitor;
          if (!SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar))
            continue;
          (edge == ABE_BOTTOM ? rect.bottom : edge == ABE_RIGHT ? rect.right : edge == ABE_TOP ? rect.top : rect.left) +=
              edge == ABE_BOTTOM || edge == ABE_RIGHT ? -1 : 1;
          break;
        }
      }
    }
    return result;
  }

  // Also right before a press and a release: for SDL the pointer left the window,
  // and the page hears about that later than about the pointer being here.
  void overMaximizeButton(LPARAM at)
  {
    POINT p = {GET_X_LPARAM(at), GET_Y_LPARAM(at)};
    ScreenToClient(hwnd_, &p);
    overMaximize_ = true;
    client_.framePointerMoved(p.x, p.y);
  }

  void leaveMaximizeButton()
  {
    if (!overMaximize_)
      return;
    overMaximize_ = false;
    client_.framePointerLeft();
    if (maximizePressed_)
      client_.framePointerButton(false);
    maximizePressed_ = false;
  }

  LRESULT handle(UINT message, WPARAM w, LPARAM l)
  {
    switch (message) {
    case WM_NCCALCSIZE: return calcSize(w, l);
    case WM_NCHITTEST: return hitTest(l);

    case WM_NCMOUSEMOVE:
      if (w == HTMAXBUTTON) {
        TRACKMOUSEEVENT track = {sizeof track, TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
        TrackMouseEvent(&track);
        overMaximizeButton(l);
      } else {
        leaveMaximizeButton();
      }
      break;
    case WM_MOUSEMOVE:
    case WM_NCMOUSELEAVE: leaveMaximizeButton(); break;
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
      if (w == HTMAXBUTTON) {
        // The default handling would draw a caption button from another era.
        maximizePressed_ = true;
        overMaximizeButton(l);
        client_.framePointerButton(true);
        return 0;
      }
      client_.dragAreaPressed();
      break;
    case WM_NCLBUTTONUP:
      if (w == HTMAXBUTTON) {
        if (maximizePressed_) {
          maximizePressed_ = false;
          overMaximizeButton(l);
          client_.framePointerButton(false);
        }
        return 0;
      }
      break;
    case WM_NCRBUTTONDOWN: client_.dragAreaPressed(); break;

    case WM_SYSCOMMAND:
      // SDL swallows this to silence Alt+letter; the window menu should work.
      if ((w & 0xfff0) == SC_KEYMENU && l == ' ')
        return DefWindowProcW(hwnd_, message, w, l);
      break;

    case WM_GETMINMAXINFO: {
      const LRESULT result = forward(message, w, l);
      auto* info = reinterpret_cast<MINMAXINFO*>(l);
      const RECT work = workArea(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST));
      const int frame = frameThickness();
      info->ptMinTrackSize.x = std::min<LONG>(std::lround(static_cast<float>(options_.minWidth) * scale()) + 2 * frame, work.right - work.left);
      info->ptMinTrackSize.y = std::min<LONG>(std::lround(static_cast<float>(options_.minHeight) * scale()) + frame + captionHeight(), work.bottom - work.top);
      return result;
    }

    case WM_ERASEBKGND: {
      RECT r;
      GetClientRect(hwnd_, &r);
      FillRect(reinterpret_cast<HDC>(w), &r, brush_);
      return 1;
    }

    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP:
      if (modal_++ == 0)
        SetTimer(hwnd_, kModalTimer, USER_TIMER_MINIMUM, nullptr);
      break;
    case WM_EXITSIZEMOVE:
    case WM_EXITMENULOOP:
      if (modal_ > 0 && --modal_ == 0)
        KillTimer(hwnd_, kModalTimer);
      break;
    case WM_TIMER:
      if (w == kModalTimer) {
        client_.modalTick();
        return 0;
      }
      break;

    case WM_GETDPISCALEDSIZE:
      // SDL's answer assumes a caption. Without one the system's linear scaling
      // is right.
      return FALSE;
    case WM_DPICHANGED: {
      // First, because the size change below already draws.
      dpi_ = HIWORD(w);
      const LRESULT result = forward(message, w, l);
      if (state_.fullscreen)
        coverMonitor(); // SDL took the size the system suggests for a framed window
      positionChanged();
      return result;
    }
    case WM_WINDOWPOSCHANGING: {
      const LRESULT result = forward(message, w, l);
      // Window arrangers put a new window into its last place a moment after it
      // opened. Full screen only ever follows to another monitor.
      auto& p = *reinterpret_cast<WINDOWPOS*>(l);
      if (state_.fullscreen && !(p.flags & SWP_NOMOVE && p.flags & SWP_NOSIZE)) {
        RECT r;
        GetWindowRect(hwnd_, &r);
        if (!(p.flags & SWP_NOMOVE))
          OffsetRect(&r, p.x - r.left, p.y - r.top);
        MONITORINFO info = {sizeof info, {}, {}, 0};
        if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONULL), &info)) { // not while minimised
          r = info.rcMonitor;
          p.x = r.left, p.y = r.top, p.cx = r.right - r.left, p.cy = r.bottom - r.top;
          p.flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
        }
      }
      return result;
    }
    case WM_WINDOWPOSCHANGED: {
      const LRESULT result = forward(message, w, l);
      positionChanged();
      return result;
    }
    case WM_DISPLAYCHANGE: {
      const LRESULT result = forward(message, w, l);
      if (ready_ && state_.fullscreen)
        coverMonitor(); // the resolution may be another one
      if (ready_)
        client_.displayChanged();
      return result;
    }
    case WM_ACTIVATE: {
      const LRESULT result = forward(message, w, l);
      const bool active = LOWORD(w) != WA_INACTIVE;
      if (ready_ && active != state_.active) {
        state_.active = active;
        client_.windowStateChanged(state_);
      }
      return result;
    }
    case WM_ENDSESSION:
      if (w)
        savePlacement();
      break;
    default: break;
    }
    return forward(message, w, l);
  }

  WindowOptions options_;
  WindowClient& client_;
  SDL_Window* window_ = nullptr;
  HWND hwnd_ = nullptr;
  WNDPROC sdlProc_ = nullptr;
  HBRUSH brush_ = nullptr;
  HMONITOR monitor_ = nullptr;
  UINT dpi_ = 96, drawnDpi_ = 0;
  int width_ = 1, height_ = 1, modal_ = 0;
  WindowState state_;
  WINDOWPLACEMENT beforeFullscreen_ = {};
  RECT rectBeforeFullscreen_ = {};
  bool snappedBeforeFullscreen_ = false;
  bool ready_ = false, startMaximized_ = false, overMaximize_ = false, maximizePressed_ = false;
};

} // namespace

void Window::prepare() {}

std::unique_ptr<Window> Window::create(const WindowOptions& options, WindowClient& client, std::string& error)
{
  auto window = std::make_unique<WindowsWindow>(options, client);
  if (!window->open(error))
    return nullptr;
  return window;
}

} // namespace shard::ui

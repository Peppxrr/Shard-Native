// Common part of the programs the Game Capture tests hook: a small window that
// never takes the focus and shows four known colours, drawn by one graphics
// API as often as possible up to about 250 times a second.
//
//   shard_hook_fixture_<api>.exe <title> [width height [option...]]
//
// The test drives it with window messages. It ends by itself after a minute in
// case the test that started it is gone.
#pragma once

#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace fixture {

inline constexpr UINT kResize = WM_APP + 1; // wparam, lparam: new client size
inline constexpr UINT kPhase = WM_APP + 2;  // wparam: pattern phase

struct Color {
  uint8_t r, g, b;
};

// Distinct in every channel, so that a swapped channel order or an upside-down
// image cannot pass: top-left, top-right, bottom-left, bottom-right.
inline constexpr Color kColors[4] = {{200, 40, 20}, {30, 180, 60}, {25, 60, 210}, {240, 230, 120}};

// Colour of a quadrant (index as above); each phase rotates the colours.
constexpr Color quadrantColor(int quadrant, int phase) { return kColors[(quadrant + phase) % 4]; }

struct Options {
  std::wstring title;
  int width = 320, height = 180;
  std::vector<std::wstring> flags;
  bool has(const wchar_t* flag) const
  {
    for (const auto& f : flags)
      if (f == flag)
        return true;
    return false;
  }
};

class Renderer {
public:
  virtual ~Renderer() = default;
  virtual bool init(HWND window, int width, int height, const Options& options) = 0;
  virtual bool resize(int width, int height) = 0;
  virtual bool draw(int width, int height, int phase) = 0;
};

// Pixel rectangle of a quadrant.
inline RECT quadrantRect(int quadrant, int width, int height)
{
  const int x = width / 2, y = height / 2;
  return RECT{quadrant % 2 ? x : 0, quadrant / 2 ? y : 0, quadrant % 2 ? width : x, quadrant / 2 ? height : y};
}

struct State {
  int width = 0, height = 0, phase = 0;
  bool resized = false, quit = false;
};
inline State state;

inline LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
  switch (message) {
  case kResize: {
    RECT rect = {0, 0, static_cast<LONG>(wparam), static_cast<LONG>(lparam)};
    AdjustWindowRectExForDpi(&rect, static_cast<DWORD>(GetWindowLongW(window, GWL_STYLE)), FALSE,
                             static_cast<DWORD>(GetWindowLongW(window, GWL_EXSTYLE)), GetDpiForWindow(window));
    SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return 0;
  }
  case kPhase: state.phase = static_cast<int>(wparam); return 0;
  case WM_SIZE:
    if (wparam != SIZE_MINIMIZED && (LOWORD(lparam) != state.width || HIWORD(lparam) != state.height)) {
      state.width = LOWORD(lparam);
      state.height = HIWORD(lparam);
      state.resized = true;
    }
    return 0;
  case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
  case WM_DESTROY: state.quit = true; return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

inline int run(Renderer& renderer, int argc, wchar_t** argv)
{
  if (argc < 2)
    return 2;
  Options options;
  options.title = argv[1];
  if (argc >= 4) {
    options.width = _wtoi(argv[2]);
    options.height = _wtoi(argv[3]);
  }
  for (int i = 4; i < argc; ++i)
    options.flags.emplace_back(argv[i]);

  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  WNDCLASSW windowClass = {};
  windowClass.style = CS_OWNDC;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpfnWndProc = windowProc;
  windowClass.lpszClassName = L"ShardHookFixture";
  windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
  if (!RegisterClassW(&windowClass))
    return 3;

  const bool borderless = options.has(L"borderless");
  if (borderless) {
    options.width = GetSystemMetrics(SM_CXSCREEN);
    options.height = GetSystemMetrics(SM_CYSCREEN);
  }
  const DWORD style = borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
  RECT rect = {0, 0, options.width, options.height};
  AdjustWindowRectExForDpi(&rect, style, FALSE, WS_EX_NOACTIVATE, GetDpiForSystem());
  const HWND window = CreateWindowExW(WS_EX_NOACTIVATE, windowClass.lpszClassName, options.title.c_str(), style,
                                      borderless ? 0 : 40, borderless ? 0 : 40, rect.right - rect.left,
                                      rect.bottom - rect.top, nullptr, nullptr, windowClass.hInstance, nullptr);
  if (!window)
    return 4;
  RECT client = {};
  GetClientRect(window, &client);
  state.width = client.right;
  state.height = client.bottom;
  state.resized = false;
  if (!renderer.init(window, state.width, state.height, options))
    return 77; // the API or format is not available here
  // Behind everything else, so that it disturbs nobody.
  SetWindowPos(window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);

  const ULONGLONG endMs = GetTickCount64() + 60'000;
  while (!state.quit && GetTickCount64() < endMs) {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (state.resized) {
      state.resized = false;
      if (!renderer.resize(state.width, state.height))
        return 5;
    }
    if (!renderer.draw(state.width, state.height, state.phase))
      return 6;
    Sleep(4);
  }
  return 0;
}

} // namespace fixture

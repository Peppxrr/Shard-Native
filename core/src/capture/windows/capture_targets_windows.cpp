// Window, display and power queries behind capture/capture_targets.h, ported
// from the old core/src/platform/windows/capture_windows.cpp.

#include "capture/capture_targets.h"

#include "capture/windows/hook/vulkan_layer.h"
#include "capture_resilience.h"
#include "log.h"
#include "platform/windows/win_util.h"

#include <windows.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
// Callback-mode display and suspend/resume notifications. No message window
// is required, so recovery remains active in this headless core process.
#include <powersetting.h>
#include <powrprof.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <vector>

namespace shard::capture {

namespace {

using win::utf8FromWide;

HMONITOR monitorHandle(int index)
{
  struct Context { int index; int current = 0; HMONITOR monitor = nullptr; } context{index};
  EnumDisplayMonitors(nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM param) -> BOOL {
        auto& state = *reinterpret_cast<Context*>(param);
        if (state.current++ != state.index) return TRUE;
        state.monitor = monitor;
        return FALSE;
      }, reinterpret_cast<LPARAM>(&context));
  return context.monitor;
}

ULONG CALLBACK capturePowerCallback(PVOID context, ULONG type, PVOID setting)
{
  auto* state = static_cast<CaptureRecoveryState*>(context);
  if (!state)
    return ERROR_SUCCESS;

  if (type == PBT_APMRESUMEAUTOMATIC || type == PBT_APMRESUMECRITICAL || type == PBT_APMRESUMESUSPEND) {
    state->onResume();
  } else if (type == PBT_POWERSETTINGCHANGE && setting) {
    const auto* change = static_cast<const POWERBROADCAST_SETTING*>(setting);
    if (IsEqualGUID(change->PowerSetting, GUID_CONSOLE_DISPLAY_STATE) && change->DataLength >= sizeof(DWORD)) {
      DWORD displayState = 0;
      std::memcpy(&displayState, change->Data, sizeof(displayState));
      state->onDisplayState(static_cast<int>(displayState));
    }
  }
  return ERROR_SUCCESS;
}

} // namespace

const MethodNames& methodNames()
{
  static const MethodNames names{"wgc_monitor", "wgc_window", "game_capture", "WGC"};
  return names;
}

void setStateDirectory(const std::string&) {}

std::string hookPayloadDir(const std::string& coreBinDir)
{
  return (std::filesystem::path(coreBinDir) / "obs-hook").string();
}

bool registerVulkanLayer(const std::string& payloadDir, std::string& error)
{
  return hook::registerVulkanLayer(payloadDir, error);
}

void unregisterVulkanLayer(const std::string& payloadDir) { hook::unregisterVulkanLayer(payloadDir); }

bool windowSourceIsIndependent() { return true; }

bool hookRecreationResets() { return true; }

uintptr_t findSubjectWindow(const CaptureSubject& subject)
{
  struct Candidate {
    const CaptureSubject* subject;
    HWND window = nullptr;
    int score = -1;
    long area = -1;
  } candidate{&subject};

  EnumWindows(
      [](HWND window, LPARAM param) -> BOOL {
        Candidate* best = reinterpret_cast<Candidate*>(param);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid != best->subject->pid || !IsWindowVisible(window))
          return TRUE;

        wchar_t titleW[512] = {};
        wchar_t classW[256] = {};
        GetWindowTextW(window, titleW, static_cast<int>(std::size(titleW)));
        GetClassNameW(window, classW, static_cast<int>(std::size(classW)));
        const std::string title = utf8FromWide(titleW);
        const std::string cls = utf8FromWide(classW);
        int score = 0;
        if (!best->subject->cls.empty() && cls == best->subject->cls)
          score += 2;
        if (!best->subject->title.empty() && title == best->subject->title)
          score += 1;

        RECT rect = {};
        long area = 0;
        if (GetWindowRect(window, &rect))
          area = (rect.right - rect.left) * (rect.bottom - rect.top);
        if (score > best->score || (score == best->score && area > best->area)) {
          best->window = window;
          best->score = score;
          best->area = area;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&candidate));

  return reinterpret_cast<uintptr_t>(candidate.window);
}

bool windowMinimized(uintptr_t window)
{
  const HWND hwnd = reinterpret_cast<HWND>(window);
  return hwnd && IsIconic(hwnd);
}

bool windowLiveForPid(uintptr_t window, uint32_t pid)
{
  DWORD targetPid = 0;
  const HWND currentWindow = reinterpret_cast<HWND>(window);
  return currentWindow && IsWindow(currentWindow) && IsWindowVisible(currentWindow) &&
         GetWindowThreadProcessId(currentWindow, &targetPid) && targetPid == pid;
}

std::optional<WindowIdentity> windowIdentity(uintptr_t window)
{
  const HWND hwnd = reinterpret_cast<HWND>(window);
  if (!hwnd || !IsWindow(hwnd))
    return std::nullopt;
  wchar_t title[512] = {}, cls[256] = {};
  GetWindowTextW(hwnd, title, static_cast<int>(std::size(title)));
  GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls)));
  return WindowIdentity{utf8FromWide(title), utf8FromWide(cls)};
}

std::optional<CaptureSize> windowClientSize(uintptr_t window)
{
  const HWND hwnd = reinterpret_cast<HWND>(window);
  RECT client = {};
  if (!hwnd || !IsWindow(hwnd) || !GetClientRect(hwnd, &client))
    return std::nullopt;
  return CaptureSize{static_cast<uint32_t>(std::max<LONG>(0, client.right - client.left)),
                     static_cast<uint32_t>(std::max<LONG>(0, client.bottom - client.top))};
}

WindowSceneCrop windowSceneCrop(uintptr_t windowHandle, uint32_t sourceWidth, uint32_t sourceHeight)
{
  WindowSceneCrop result;
  const HWND window = reinterpret_cast<HWND>(windowHandle);
  RECT client = {};
  RECT frame = {};
  POINT clientOrigin = {};
  if (sourceWidth && sourceHeight && window && !IsIconic(window) && GetClientRect(window, &client) &&
      ClientToScreen(window, &clientOrigin) &&
      SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) {
    const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    const int64_t clientHeight = client.bottom - client.top;
    const uint32_t captionInset =
        (style & WS_CAPTION) == WS_CAPTION && clientOrigin.y > frame.top
            ? captionBoundaryInset(GetDpiForWindow(window))
            : 0;
    const ClientAreaCrop crop =
        computeClientAreaCrop(sourceWidth, sourceHeight, frame.left, frame.top, clientOrigin.x,
                              clientOrigin.y + captionInset, client.right - client.left,
                              clientHeight - captionInset);
    if (crop.valid) {
      result.valid = true;
      result.left = crop.left;
      result.top = crop.top;
      result.right = crop.right;
      result.bottom = crop.bottom;
      // The small caption-boundary inset is display cleanup, not a change
      // in the game's aspect ratio. Keep video geometry consistent with
      // the hook/client so fallback switching cannot discard replay history.
      const auto clientCrop = computeClientAreaCrop(sourceWidth, sourceHeight, frame.left, frame.top,
          clientOrigin.x, clientOrigin.y, client.right - client.left, clientHeight);
      if (clientCrop.valid)
        result.clientSize = {sourceWidth - clientCrop.left - clientCrop.right,
                             sourceHeight - clientCrop.top - clientCrop.bottom};
    }
  }
  return result;
}

uintptr_t displayForTarget(bool windowSubject, uintptr_t window, int monitorIndex)
{
  return selectCaptureMonitor(windowSubject, window, monitorIndex,
      [](uintptr_t hwnd) {
        const HWND window = reinterpret_cast<HWND>(hwnd);
        return IsWindow(window) ? reinterpret_cast<uintptr_t>(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)) : 0;
      },
      [](int index) { return reinterpret_cast<uintptr_t>(monitorHandle(index)); });
}

CaptureDisplayState queryCaptureDisplay(uintptr_t display)
{
  const HMONITOR monitor = reinterpret_cast<HMONITOR>(display);
  CaptureDisplayState result;
  result.monitor = reinterpret_cast<uintptr_t>(monitor);
  MONITORINFOEXW info = {};
  info.cbSize = sizeof(info);
  if (!monitor || !GetMonitorInfoW(monitor, &info)) return result;
  result.name = utf8FromWide(info.szDevice);

  // Map the selected GDI display to an active DisplayConfig target. Query
  // failures remain unknown, rather than silently claiming SDR. Topology can
  // change between sizing and querying; retry that race a bounded three times.
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) break;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    const LONG status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                                           &modeCount, modes.data(), nullptr);
    if (status == ERROR_INSUFFICIENT_BUFFER) continue;
    if (status != ERROR_SUCCESS) break;
    for (UINT32 i = 0; i < pathCount; ++i) {
      const auto& path = paths[i];
      DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
      source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                       path.sourceInfo.adapterId, path.sourceInfo.id};
      if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
          wcscmp(source.viewGdiDeviceName, info.szDevice) != 0) continue;
      DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color = {};
      color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(color),
                      path.targetInfo.adapterId, path.targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS)
        result.advancedColor = color.advancedColorEnabled != 0;
#if NTDDI_VERSION >= NTDDI_WIN11_GA
      // On newer Windows, ACM/WCG and HDR are distinct advanced-color modes.
      DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 color2 = {};
      color2.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(color2),
                       path.targetInfo.adapterId, path.targetInfo.id};
      if (DisplayConfigGetDeviceInfo(&color2.header) == ERROR_SUCCESS) {
        result.advancedColor = color2.advancedColorActive != 0;
        result.hdr = color2.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
      }
#endif
      break;
    }
    break;
  }
  // Older Windows lacks the separate HDR state API. Use the OS-reported
  // active DXGI output color space, not luminance, bit depth or probe pixels.
  if (!result.hdr.has_value()) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
      for (UINT i = 0; !result.hdr.has_value(); ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(i, &adapter) != S_OK) break;
        for (UINT j = 0; ; ++j) {
          ComPtr<IDXGIOutput> output;
          if (adapter->EnumOutputs(j, &output) != S_OK) break;
          DXGI_OUTPUT_DESC desc = {};
          if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor) continue;
          ComPtr<IDXGIOutput6> output6;
          DXGI_OUTPUT_DESC1 desc1 = {};
          if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&desc1)))
            result.hdr = desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
          break;
        }
      }
    }
  }
  return result;
}

bool processAlive(uint32_t pid)
{
  // A handle can outlive the process (OBS holds one to a hooked target), so
  // check the exit state. Protected processes may refuse even limited query
  // access while running; only a missing PID is treated as exited.
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!h)
    return GetLastError() == ERROR_ACCESS_DENIED;
  DWORD exitCode = 0;
  const bool alive = GetExitCodeProcess(h, &exitCode) && exitCode == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
}

struct SystemEventSubscription::Impl {
  DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS powerSubscription = {};
  HPOWERNOTIFY displayNotification = nullptr;
  HPOWERNOTIFY suspendNotification = nullptr;
};

SystemEventSubscription::SystemEventSubscription(CaptureRecoveryState& state) : impl_(std::make_unique<Impl>())
{
  impl_->powerSubscription.Callback = capturePowerCallback;
  impl_->powerSubscription.Context = &state;
  const DWORD displayResult = PowerSettingRegisterNotification(&GUID_CONSOLE_DISPLAY_STATE, DEVICE_NOTIFY_CALLBACK,
                                       reinterpret_cast<HANDLE>(&impl_->powerSubscription),
                                       &impl_->displayNotification);
  if (displayResult != ERROR_SUCCESS) {
    logFormat("capture: display notification registration failed (%lu)", displayResult);
    impl_->displayNotification = nullptr;
  }
  const DWORD suspendResult = PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK,
                                             reinterpret_cast<HANDLE>(&impl_->powerSubscription),
                                             &impl_->suspendNotification);
  if (suspendResult != ERROR_SUCCESS) {
    logFormat("capture: suspend notification registration failed (%lu)", suspendResult);
    impl_->suspendNotification = nullptr;
  }
}

SystemEventSubscription::~SystemEventSubscription()
{
  if (impl_->displayNotification)
    PowerSettingUnregisterNotification(impl_->displayNotification);
  if (impl_->suspendNotification)
    PowerUnregisterSuspendResumeNotification(impl_->suspendNotification);
}

} // namespace shard::capture

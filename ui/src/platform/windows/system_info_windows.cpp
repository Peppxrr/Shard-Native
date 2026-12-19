#include "platform/system_info.h"

#include "platform/windows/win_util.h"

#include <dxgi1_6.h>
#include <shellscalingapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <map>

namespace shard::ui::platform {

namespace {

std::string registryText(const wchar_t* key, const wchar_t* name)
{
  wchar_t text[512];
  DWORD size = sizeof(text);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, text, &size) != ERROR_SUCCESS)
    return {};
  std::string out = narrow(text);
  while (!out.empty() && out.back() == ' ')
    out.pop_back();
  return out;
}

// Monitor model names ("LG ULTRAGEAR") by GDI device name ("\\.\DISPLAY1").
std::map<std::wstring, std::wstring> monitorNames()
{
  std::map<std::wstring, std::wstring> names;
  UINT32 pathCount = 0, modeCount = 0;
  std::vector<DISPLAYCONFIG_PATH_INFO> paths;
  std::vector<DISPLAYCONFIG_MODE_INFO> modes;
  LONG result = ERROR_SUCCESS;
  do { // the topology can change between the two calls
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
      return names;
    paths.resize(pathCount);
    modes.resize(modeCount);
    result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
  } while (result == ERROR_INSUFFICIENT_BUFFER);
  if (result != ERROR_SUCCESS)
    return names;
  for (UINT32 i = 0; i < pathCount; ++i) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
    source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source), paths[i].sourceInfo.adapterId,
                     paths[i].sourceInfo.id};
    DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
    target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target), paths[i].targetInfo.adapterId,
                     paths[i].targetInfo.id};
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
        DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS && target.monitorFriendlyDeviceName[0])
      names[source.viewGdiDeviceName] = target.monitorFriendlyDeviceName;
  }
  return names;
}

std::vector<GpuInfo> listGpus()
{
  std::vector<GpuInfo> gpus;
  Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
    return gpus;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
      continue;
    GpuInfo gpu;
    gpu.name = narrow(desc.Description);
    gpu.vendorId = desc.VendorId;
    gpu.deviceId = desc.DeviceId;
    gpu.dedicatedMb = desc.DedicatedVideoMemory >> 20;
    LARGE_INTEGER version{};
    if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version)))
      gpu.driver = std::to_string(HIWORD(version.HighPart)) + "." + std::to_string(LOWORD(version.HighPart)) + "." +
                   std::to_string(HIWORD(version.LowPart)) + "." + std::to_string(LOWORD(version.LowPart));
    gpus.push_back(std::move(gpu));
  }
  return gpus;
}

} // namespace

std::vector<DisplayInfo> listDisplays()
{
  struct Context {
    std::vector<DisplayInfo> displays;
    std::map<std::wstring, std::wstring> names = monitorNames();
  } context;
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM param) -> BOOL {
        auto& context = *reinterpret_cast<Context*>(param);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info))
          return TRUE;
        DisplayInfo display;
        const auto name = context.names.find(info.szDevice);
        display.name = name != context.names.end() ? narrow(name->second)
                                                   : "Display " + std::to_string(context.displays.size() + 1);
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (EnumDisplayDevicesW(info.szDevice, 0, &device, EDD_GET_DEVICE_INTERFACE_NAME))
          display.id = narrow(device.DeviceID);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) {
          display.width = static_cast<int>(mode.dmPelsWidth);
          display.height = static_cast<int>(mode.dmPelsHeight);
          display.refreshHz = mode.dmDisplayFrequency > 1 ? mode.dmDisplayFrequency : 0;
        }
        UINT dpiX = 96, dpiY = 96;
        if (SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)))
          display.scale = dpiX / 96.0;
        display.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
        context.displays.push_back(std::move(display));
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&context));
  std::stable_sort(context.displays.begin(), context.displays.end(),
                   [](const DisplayInfo& a, const DisplayInfo& b) { return a.primary > b.primary; });
  return std::move(context.displays);
}

SystemInfo readSystemInfo()
{
  SystemInfo out;
  out.platform = "windows";
  // GetVersionEx reports what the manifest supports; RtlGetVersion is honest.
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  OSVERSIONINFOW version{sizeof(version)};
  if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
    if (const auto rtlGetVersion = reinterpret_cast<RtlGetVersionFn>(
            reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion"))))
      rtlGetVersion(&version);
  out.release = std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) + "." +
                std::to_string(version.dwBuildNumber);
  out.version = registryText(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"ProductName");
  // The registry value still says "Windows 10" on Windows 11.
  if (version.dwBuildNumber >= 22000)
    if (const size_t ten = out.version.find("Windows 10"); ten != std::string::npos)
      out.version.replace(ten, 10, "Windows 11");
  if (const std::string update = registryText(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"DisplayVersion");
      !update.empty())
    out.version += " " + update;
  SYSTEM_INFO system{};
  GetNativeSystemInfo(&system);
  out.arch = system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64 ? "arm64" : "x64";
  out.logicalCores = static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
  out.uptimeSec = GetTickCount64() / 1000;
  out.cpu = registryText(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  if (GlobalMemoryStatusEx(&memory)) {
    out.totalMb = memory.ullTotalPhys >> 20;
    out.freeMb = memory.ullAvailPhys >> 20;
  }
  out.gpus = listGpus();
  out.displays = listDisplays();
  return out;
}

} // namespace shard::ui::platform

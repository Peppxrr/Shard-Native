// Device lookup, device notifications, process snapshot and the Windows
// CaptureBackend.
#include "audio/audio_engine.h"
#include "audio/windows/wasapi_common.h"

#include <combaseapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cstdio>
#include <map>

namespace shard::audio {

namespace win {

std::string utf8(const wchar_t* text)
{
  if (!text || !*text)
    return {};
  const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  if (length <= 1)
    return {};
  std::string out(static_cast<size_t>(length - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), length, nullptr, nullptr);
  return out;
}

std::wstring wide(const std::string& text)
{
  if (text.empty())
    return {};
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  if (length <= 1)
    return {};
  std::wstring out(static_cast<size_t>(length - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), length);
  return out;
}

std::string hrText(HRESULT hr)
{
  char buffer[16];
  std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(hr));
  return buffer;
}

std::string deviceId(IMMDevice* device)
{
  LPWSTR raw = nullptr;
  if (!device || FAILED(device->GetId(&raw)))
    return {};
  std::string id = utf8(raw);
  CoTaskMemFree(raw);
  return id;
}

std::string deviceName(IMMDevice* device)
{
  std::string name;
  ComPtr<IPropertyStore> properties;
  if (device && SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties))) {
    PROPVARIANT value;
    PropVariantInit(&value);
    if (SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR)
      name = utf8(value.pwszVal);
    PropVariantClear(&value);
  }
  return name;
}

HRESULT findDevice(IMMDeviceEnumerator* enumerator, bool input, const std::string& id, ComPtr<IMMDevice>& device)
{
  if (!enumerator)
    return E_POINTER;
  return id == "default" ? enumerator->GetDefaultAudioEndpoint(input ? eCapture : eRender,
                                                               input ? eCommunications : eConsole, &device)
                         : enumerator->GetDevice(wide(id).c_str(), &device);
}

// ---------------------------------------------------------- device events --

struct DeviceEvents::Listeners {
  std::mutex mutex;
  std::vector<std::pair<EDataFlow, HANDLE>> events;

  void signal(EDataFlow flow)
  {
    std::lock_guard<std::mutex> lock(mutex);
    for (const auto& [wanted, event] : events) {
      if (flow == eAll || flow == wanted)
        SetEvent(event);
    }
  }
};

class DeviceEvents::Client
  : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                        Microsoft::WRL::FtmBase, IMMNotificationClient> {
public:
  explicit Client(std::shared_ptr<Listeners> listeners) : listeners_(std::move(listeners)) {}

  STDMETHOD(OnDefaultDeviceChanged)(EDataFlow flow, ERole role, LPCWSTR id) override
  {
    // Without a new default the old stream fails by itself and retries.
    if (id && role == (flow == eCapture ? eCommunications : eConsole))
      listeners_->signal(flow);
    return S_OK;
  }
  STDMETHOD(OnDeviceStateChanged)(LPCWSTR, DWORD state) override
  {
    if (state == DEVICE_STATE_ACTIVE)
      listeners_->signal(eAll);
    return S_OK;
  }
  STDMETHOD(OnDeviceAdded)(LPCWSTR) override
  {
    listeners_->signal(eAll);
    return S_OK;
  }
  STDMETHOD(OnDeviceRemoved)(LPCWSTR) override { return S_OK; }
  STDMETHOD(OnPropertyValueChanged)(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
  std::shared_ptr<Listeners> listeners_;
};

DeviceEvents::DeviceEvents() : listeners_(std::make_shared<Listeners>())
{
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_))))
    return;
  client_ = Microsoft::WRL::Make<Client>(listeners_);
  if (client_ && FAILED(enumerator_->RegisterEndpointNotificationCallback(client_.Get())))
    client_.Reset();
}

DeviceEvents::~DeviceEvents()
{
  if (client_)
    enumerator_->UnregisterEndpointNotificationCallback(client_.Get());
}

void DeviceEvents::add(EDataFlow flow, HANDLE event)
{
  std::lock_guard<std::mutex> lock(listeners_->mutex);
  listeners_->events.emplace_back(flow, event);
}

void DeviceEvents::remove(HANDLE event)
{
  std::lock_guard<std::mutex> lock(listeners_->mutex);
  std::erase_if(listeners_->events, [&](const auto& entry) { return entry.second == event; });
}

// ------------------------------------------------------- process snapshot --

std::vector<AudioProcess> ProcessSnapshot::take()
{
  std::vector<AudioProcess> processes;
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE)
    return processes;
  processes.reserve(previous_.size() + 16);
  PROCESSENTRY32W entry = {};
  entry.dwSize = sizeof(entry);
  for (BOOL ok = Process32FirstW(snapshot, &entry); ok; ok = Process32NextW(snapshot, &entry)) {
    CharLowerW(entry.szExeFile);
    AudioProcess process{entry.th32ProcessID, entry.th32ParentProcessID, utf8(entry.szExeFile), 0};
    const auto known = std::lower_bound(previous_.begin(), previous_.end(), process.pid,
                                        [](const AudioProcess& a, uint32_t pid) { return a.pid < pid; });
    if (known != previous_.end() && known->pid == process.pid && known->parentPid == process.parentPid &&
        known->exe == process.exe) {
      process.createTime = known->createTime;
    } else if (process.pid > 4) {
      if (HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process.pid)) {
        FILETIME created = {}, exited = {}, kernel = {}, user = {};
        if (GetProcessTimes(handle, &created, &exited, &kernel, &user))
          process.createTime = (static_cast<uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
        CloseHandle(handle);
      }
    }
    processes.push_back(std::move(process));
  }
  CloseHandle(snapshot);
  previous_ = processes;
  std::sort(previous_.begin(), previous_.end(), [](const AudioProcess& a, const AudioProcess& b) { return a.pid < b.pid; });
  return processes;
}

namespace {

// Keeps the process's multithreaded apartment alive, so COM objects shared
// between the engine's threads outlive any one of them.
class ApartmentLease {
public:
  ApartmentLease() { held_ = SUCCEEDED(CoIncrementMTAUsage(&cookie_)); }
  ~ApartmentLease()
  {
    if (held_)
      CoDecrementMTAUsage(cookie_);
  }
  ApartmentLease(const ApartmentLease&) = delete;
  ApartmentLease& operator=(const ApartmentLease&) = delete;

private:
  CO_MTA_USAGE_COOKIE cookie_ = {};
  bool held_ = false;
};

DWORD windowsBuild()
{
  // GetVersionEx reports the version the manifest claims support for.
  using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
  OSVERSIONINFOW info = {};
  info.dwOSVersionInfoSize = sizeof(info);
  if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll")) {
    const auto query =
        reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "RtlGetVersion")));
    if (query && query(&info) == 0)
      return info.dwMajorVersion >= 10 ? info.dwBuildNumber : 0;
  }
  return 0;
}

class WasapiBackend final : public CaptureBackend {
public:
  bool supports(StreamSpec::Kind kind) const override
  {
    return kind == StreamSpec::Kind::Input || kind == StreamSpec::Kind::Output || processLoopbackSupported();
  }

  std::unique_ptr<CaptureStream> open(const StreamSpec& spec, const std::string& name, StreamFeed& feed) override
  {
    if (!events_)
      events_ = std::make_unique<DeviceEvents>();
    return openWasapiStream(spec, name, feed, *events_);
  }

  bool processLoopbackSupported() const override
  {
    // Microsoft documents 20348, but OBS (and Shard's application capture
    // before this) rely on process loopback from 19041 onwards.
    static const bool supported = windowsBuild() >= 19041;
    return supported;
  }

  std::unique_ptr<SessionScanner> scanSessions(const std::string& deviceId, std::function<void()> onNewSession) override
  {
    return createSessionScanner(deviceId, std::move(onNewSession));
  }

  std::vector<AudioProcess> processes() override { return snapshot_.take(); }

  std::string ownExecutable() const override
  {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
      const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
      if (!length)
        return {};
      if (length < path.size()) {
        path.resize(length);
        break;
      }
      path.resize(path.size() * 2);
    }
    if (const size_t slash = path.find_last_of(L"\\/"); slash != std::wstring::npos)
      path.erase(0, slash + 1);
    CharLowerW(path.data());
    return utf8(path.c_str());
  }

private:
  ApartmentLease apartment_; // first member: released after every COM object
  std::unique_ptr<DeviceEvents> events_;
  ProcessSnapshot snapshot_;
};

} // namespace
} // namespace win

std::unique_ptr<CaptureBackend> CaptureBackend::create()
{
  return std::make_unique<win::WasapiBackend>();
}

nlohmann::json listAudioDevices()
{
  using namespace win;
  nlohmann::json out = nlohmann::json::array();
  const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator)))) {
      const auto collect = [&](EDataFlow flow, bool isInput) {
        ComPtr<IMMDeviceCollection> devices;
        UINT count = 0;
        if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &devices)) ||
            FAILED(devices->GetCount(&count)))
          return;
        for (UINT i = 0; i < count; i++) {
          ComPtr<IMMDevice> device;
          if (FAILED(devices->Item(i, &device)))
            continue;
          const std::string id = deviceId(device.Get());
          if (id.empty())
            continue;
          std::string name = deviceName(device.Get());
          if (name.empty())
            name = "Unknown device";
          const bool voicemeeter = name.find("voicemeeter") != std::string::npos ||
                                   name.find("Voicemeeter") != std::string::npos ||
                                   name.find("VOICEMEETER") != std::string::npos;
          out.push_back({{"id", id}, {"name", name}, {"isInput", isInput}, {"isVoicemeeter", voicemeeter}});
        }
      };
      collect(eRender, false);
      collect(eCapture, true);
    }
  }
  if (SUCCEEDED(apartment)) // not for RPC_E_CHANGED_MODE: the thread keeps its own apartment
    CoUninitialize();
  return out;
}

} // namespace shard::audio

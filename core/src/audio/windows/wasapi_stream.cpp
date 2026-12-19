// One WASAPI capture stream: microphone, output device loopback, or process
// loopback (ActivateAudioInterfaceAsync with VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK).
//
// Event driven. A loopback stream delivers nothing while nothing plays; the
// next packet's timestamp then says where the audio resumes. Timestamps are
// the device's own qpcPosition, which shares its epoch with the media clock
// (media/clock.h). The old core used arrival times instead; SourceTimeline
// falls back to those for drivers that report nonsense.
//
// Format rules and recovery follow OBS Studio's plugins/win-wasapi (GPL-2.0):
// the engine mix format is captured as is, a lost device is retried until it
// returns, and "default" moves with the system default.
#include "audio/audio_engine.h"
#include "audio/format_converter.h"
#include "audio/windows/wasapi_common.h"
#include "log.h"
#include "media/clock.h"

#include <ksmedia.h>
#include <wrl/implements.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <thread>

namespace shard::audio::win {

namespace {

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

// Anything that arrives later than the mixer's fixed latency is useless, so
// half a second only has to cover a capture thread that was held up.
constexpr REFERENCE_TIME kDeviceBuffer = 500 * 10000;
constexpr DWORD kIdleCheckMs = 100;
constexpr DWORD kPollMs = 10;
constexpr int kMissedEventsBeforePolling = 3;

// Process loopback retries at the rate the isolation controller's failure
// count expects (audio/isolation_controller.cpp).
constexpr DWORD kProcessRetryMs = 2000;
constexpr DWORD kWindowRetryMs = 1000;
constexpr DWORD kFirstDeviceRetryMs = 250;
constexpr DWORD kMaxDeviceRetryMs = 3000;

class ActivationHandler
  : public RuntimeClass<RuntimeClassFlags<ClassicCom>, FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
  ActivationHandler() : done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
  ~ActivationHandler() override
  {
    if (done_)
      CloseHandle(done_);
  }

  HANDLE done() const { return done_; }
  HRESULT result() const { return result_; }
  ComPtr<IAudioClient> client() const { return client_; }

  STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* operation) override
  {
    HRESULT activateResult = E_FAIL;
    ComPtr<IUnknown> unknown;
    HRESULT hr = operation->GetActivateResult(&activateResult, &unknown);
    if (SUCCEEDED(hr))
      hr = activateResult;
    if (SUCCEEDED(hr))
      hr = unknown.As(&client_);
    result_ = hr;
    SetEvent(done_);
    return S_OK;
  }

private:
  HANDLE done_;
  HRESULT result_ = E_PENDING;
  ComPtr<IAudioClient> client_;
};

WAVEFORMATEXTENSIBLE floatFormat(WORD channels, DWORD sampleRate, DWORD channelMask)
{
  WAVEFORMATEXTENSIBLE format = {};
  format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  format.Format.nChannels = channels;
  format.Format.nSamplesPerSec = sampleRate;
  format.Format.wBitsPerSample = 32;
  format.Format.nBlockAlign = static_cast<WORD>(channels * 4);
  format.Format.nAvgBytesPerSec = sampleRate * format.Format.nBlockAlign;
  format.Format.cbSize = sizeof(format) - sizeof(format.Format);
  format.Samples.wValidBitsPerSample = 32;
  format.dwChannelMask = channelMask;
  format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
  return format;
}

bool isFloat(const WAVEFORMATEX& format)
{
  if (format.wBitsPerSample != 32)
    return false;
  if (format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
    return true;
  return format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && format.cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) &&
         IsEqualGUID(reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format).SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
}

DWORD channelMaskOf(const WAVEFORMATEX& format)
{
  return format.wFormatTag == WAVE_FORMAT_EXTENSIBLE && format.cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX)
             ? reinterpret_cast<const WAVEFORMATEXTENSIBLE&>(format).dwChannelMask
             : 0;
}

// ------------------------------------------------------------ app windows --

std::string executableOfProcess(DWORD pid)
{
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process)
    return {};
  wchar_t path[1024];
  DWORD length = static_cast<DWORD>(std::size(path));
  const BOOL ok = QueryFullProcessImageNameW(process, 0, path, &length);
  CloseHandle(process);
  if (!ok)
    return {};
  std::wstring name(path, length);
  if (const size_t slash = name.find_last_of(L"\\/"); slash != std::wstring::npos)
    name.erase(0, slash + 1);
  std::transform(name.begin(), name.end(), name.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return utf8(name.c_str());
}

struct WindowSearch {
  const std::string& exe;
  HWND window = nullptr;
  DWORD pid = 0;
};

// The windows OBS offers for application audio: visible top-level windows,
// minimized ones included, without tool windows. A store app's window belongs
// to the frame host; the process is the owner of the window inside it.
BOOL CALLBACK matchWindow(HWND window, LPARAM parameter)
{
  auto& search = *reinterpret_cast<WindowSearch*>(parameter);
  if (!IsWindowVisible(window) || (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
    return TRUE;
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  wchar_t className[64] = {};
  GetClassNameW(window, className, static_cast<int>(std::size(className)));
  if (wcscmp(className, L"ApplicationFrameWindow") == 0) {
    for (HWND child = FindWindowExW(window, nullptr, nullptr, nullptr); child;
         child = FindWindowExW(window, child, nullptr, nullptr)) {
      DWORD childPid = 0;
      GetWindowThreadProcessId(child, &childPid);
      if (childPid && childPid != pid) {
        pid = childPid;
        break;
      }
    }
  }
  if (!pid || executableOfProcess(pid) != search.exe)
    return TRUE;
  search.window = window;
  search.pid = pid;
  return FALSE;
}

// ----------------------------------------------------------------- stream --

class WasapiStream final : public CaptureStream {
public:
  WasapiStream(const StreamSpec& spec, std::string name, StreamFeed& feed, DeviceEvents& events)
    : spec_(spec), name_(std::move(name)), feed_(feed), events_(events),
      stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)), changed_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      ready_(CreateEventW(nullptr, FALSE, FALSE, nullptr))
  {
    if (isDevice())
      events_.add(spec_.kind == StreamSpec::Kind::Input ? eCapture : eRender, changed_);
    thread_ = std::thread([this] { run(); });
  }

  ~WasapiStream() override
  {
    SetEvent(stop_);
    thread_.join();
    if (isDevice())
      events_.remove(changed_);
    CloseHandle(stop_);
    CloseHandle(changed_);
    CloseHandle(ready_);
  }

  StreamState state() const override { return state_; }
  uint32_t failures() const override { return failures_; }
  long lastError() const override { return lastError_; }
  int64_t capturingSinceUs() const override { return capturingSince_; }

private:
  bool isDevice() const { return spec_.kind == StreamSpec::Kind::Input || spec_.kind == StreamSpec::Kind::Output; }
  bool stopped(DWORD waitMs = 0) const { return WaitForSingleObject(stop_, waitMs) == WAIT_OBJECT_0; }

  void run()
  {
    const ThreadRole role(ThreadRole::Role::Capture, "shard: audio capture");
    DWORD deviceRetry = kFirstDeviceRetryMs;
    while (!stopped()) {
      deviceChanged_ = false;
      const HRESULT hr = capture();
      const bool captured = capturingSince_.exchange(0) != 0;
      if (stopped())
        break;
      lastError_ = hr;
      state_ = FAILED(hr) ? StreamState::Failed : StreamState::Starting;
      if (FAILED(hr)) {
        // Once per outage; the retries would fill the log.
        if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) && spec_.kind == StreamSpec::Kind::AppWindow) {
          if (failures_ == 0)
            logFormat("[audio][info] event=app_not_running source=\"%s\"", name_.c_str());
        } else if (captured || failures_ == 0)
          logFormat("[audio][warn] event=%s source=\"%s\" hr=%s effect=\"silent, retrying\"",
                    captured ? "stream_lost" : "stream_failed", name_.c_str(), hrText(hr).c_str());
        failures_++;
      }
      if (deviceChanged_) {
        deviceRetry = kFirstDeviceRetryMs;
        continue;
      }
      if (!isDevice()) {
        stopped(spec_.kind == StreamSpec::Kind::AppWindow ? kWindowRetryMs : kProcessRetryMs);
        continue;
      }
      if (captured)
        deviceRetry = kFirstDeviceRetryMs;
      // Device notifications cut the wait short, so a replugged headset is back
      // at once, but never below the first step: a device that announces itself
      // and fails again must not turn this into a busy loop.
      const HANDLE waits[] = {stop_, changed_};
      if (!stopped(kFirstDeviceRetryMs))
        WaitForMultipleObjects(2, waits, FALSE, deviceRetry - kFirstDeviceRetryMs);
      deviceRetry = std::min(deviceRetry * 2, kMaxDeviceRetryMs);
    }
    enumerator_.Reset();
  }

  HRESULT activateProcessLoopback(DWORD pid, bool include, ComPtr<IAudioClient>& client)
  {
    AUDIOCLIENT_ACTIVATION_PARAMS params = {};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = pid;
    params.ProcessLoopbackParams.ProcessLoopbackMode =
        include ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
    PROPVARIANT activation = {};
    activation.vt = VT_BLOB;
    activation.blob.cbSize = sizeof(params);
    activation.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    ComPtr<ActivationHandler> handler = Microsoft::WRL::Make<ActivationHandler>();
    if (!handler || !handler->done())
      return E_OUTOFMEMORY;
    ComPtr<IActivateAudioInterfaceAsyncOperation> operation;
    const HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient),
                                                   &activation, handler.Get(), &operation);
    if (FAILED(hr))
      return hr;
    const HANDLE waits[] = {stop_, handler->done()};
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0)
      return E_ABORT; // the pending operation keeps the handler alive until it completes
    client = handler->client();
    return handler->result();
  }

  // Opens the source. On success `client` is initialized and ready to start.
  HRESULT open(ComPtr<IAudioClient>& client)
  {
    DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    WAVEFORMATEXTENSIBLE requested = floatFormat(kChannels, kSampleRate, KSAUDIO_SPEAKER_STEREO);
    const WAVEFORMATEX* format = &requested.Format;
    WAVEFORMATEX* mixFormat = nullptr;
    HRESULT hr = S_OK;
    if (isDevice()) {
      const bool input = spec_.kind == StreamSpec::Kind::Input;
      if (!enumerator_)
        hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_));
      ComPtr<IMMDevice> device;
      if (SUCCEEDED(hr))
        hr = findDevice(enumerator_.Get(), input, spec_.target, device);
      if (SUCCEEDED(hr))
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
      if (SUCCEEDED(hr))
        hr = client->GetMixFormat(&mixFormat);
      if (FAILED(hr))
        return hr;
      openedId_ = deviceId(device.Get());
      openedName_ = deviceName(device.Get());
      if (!input)
        flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
      if (isFloat(*mixFormat)) {
        format = mixFormat;
      } else {
        // Shared-mode mix formats are float in practice. Should one not be, the
        // audio engine converts; channels and rate stay the device's.
        requested = floatFormat(mixFormat->nChannels, mixFormat->nSamplesPerSec, channelMaskOf(*mixFormat));
        flags |= AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
      }
    } else {
      DWORD pid = spec_.process.pid;
      if (spec_.kind == StreamSpec::Kind::AppWindow) {
        // A row without an app must not match a program whose name is unknown.
        if (spec_.target.empty())
          return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        WindowSearch search{spec_.target};
        EnumWindows(matchWindow, reinterpret_cast<LPARAM>(&search));
        if (!search.window)
          return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        window_ = search.window;
        pid = search.pid;
      }
      // Process loopback has no mix format; it converts to whatever is asked for.
      flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;
      hr = activateProcessLoopback(pid, spec_.kind != StreamSpec::Kind::ExceptProcessTree, client);
      if (FAILED(hr))
        return hr;
      openedName_ = "process " + std::to_string(pid);
    }

    CaptureFormat captureFormat;
    captureFormat.channels = format->nChannels;
    captureFormat.sampleRate = static_cast<int>(format->nSamplesPerSec);
    captureFormat.fourPointOne = channelMaskOf(*format) == (KSAUDIO_SPEAKER_SURROUND | SPEAKER_LOW_FREQUENCY);
    std::string error;
    if (!converter_.configure(captureFormat, error)) {
      logFormat("[audio][error] event=format_unsupported source=\"%s\" channels=%d rate=%d error=\"%s\"", name_.c_str(),
                captureFormat.channels, captureFormat.sampleRate, error.c_str());
      hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
    } else {
      hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, kDeviceBuffer, 0, format, nullptr);
    }
    if (mixFormat)
      CoTaskMemFree(mixFormat);
    captureFormat_ = captureFormat;
    return hr;
  }

  bool defaultDeviceMoved()
  {
    if (spec_.target != "default")
      return false;
    ComPtr<IMMDevice> device;
    return SUCCEEDED(findDevice(enumerator_.Get(), spec_.kind == StreamSpec::Kind::Input, spec_.target, device)) &&
           deviceId(device.Get()) != openedId_;
  }

  // One open + capture run. Returns the error that ended it, or S_OK when it
  // was stopped or should simply be opened again.
  HRESULT capture()
  {
    ComPtr<IAudioClient> client;
    HRESULT hr = open(client);
    if (FAILED(hr))
      return hr;
    ComPtr<IAudioCaptureClient> packets;
    hr = client->GetService(IID_PPV_ARGS(&packets));
    ResetEvent(ready_);
    if (SUCCEEDED(hr))
      hr = client->SetEventHandle(ready_);
    if (SUCCEEDED(hr))
      hr = client->Start();
    if (FAILED(hr))
      return hr;

    failures_ = 0;
    lastError_ = S_OK;
    state_ = StreamState::Capturing;
    capturingSince_ = mediaNowUs();
    logFormat("[audio][info] event=stream_started source=\"%s\" device=\"%s\" rate=%d channels=%d", name_.c_str(),
              openedName_.c_str(), captureFormat_.sampleRate, captureFormat_.channels);

    started_ = true;
    int missedEvents = 0;
    const HANDLE waits[] = {stop_, changed_, ready_};
    for (;;) {
      const DWORD wait =
          WaitForMultipleObjects(3, waits, FALSE, missedEvents >= kMissedEventsBeforePolling ? kPollMs : kIdleCheckMs);
      if (wait == WAIT_OBJECT_0)
        break;
      if (wait == WAIT_OBJECT_0 + 1 && defaultDeviceMoved()) {
        logFormat("[audio][info] event=default_device_changed source=\"%s\"", name_.c_str());
        deviceChanged_ = true;
        break;
      }
      if (spec_.kind == StreamSpec::Kind::AppWindow && !IsWindow(window_)) {
        logFormat("[audio][info] event=app_window_closed source=\"%s\"", name_.c_str());
        break;
      }
      bool received = false;
      hr = drain(packets.Get(), received);
      if (FAILED(hr))
        break;
      // Some drivers never signal loopback streams; data without events means
      // polling is needed.
      if (wait == WAIT_OBJECT_0 + 2)
        missedEvents = 0;
      else if (wait == WAIT_TIMEOUT && received && missedEvents < kMissedEventsBeforePolling)
        missedEvents++;
    }
    client->Stop();
    return FAILED(hr) ? hr : S_OK;
  }

  HRESULT drain(IAudioCaptureClient* packets, bool& received)
  {
    for (;;) {
      UINT32 waiting = 0;
      HRESULT hr = packets->GetNextPacketSize(&waiting);
      if (FAILED(hr) || !waiting)
        return hr;
      BYTE* data = nullptr;
      UINT32 frames = 0;
      DWORD flags = 0;
      UINT64 devicePosition = 0;
      UINT64 qpc100ns = 0;
      hr = packets->GetBuffer(&data, &frames, &flags, &devicePosition, &qpc100ns);
      if (FAILED(hr))
        return hr;
      if (frames) {
        received = true;
        deliver(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : reinterpret_cast<const float*>(data), frames, flags,
                qpc100ns);
      }
      hr = packets->ReleaseBuffer(frames);
      if (FAILED(hr))
        return hr;
    }
  }

  void deliver(const float* data, UINT32 frames, DWORD flags, UINT64 qpc100ns)
  {
    const double arrived = mediaSamplesFromUs(static_cast<double>(mediaNowUs()));
    const FormatConverter::Result converted = converter_.convert(data, frames);
    CapturePacket packet;
    packet.deviceTime = qpc100ns != 0 && !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR);
    packet.discontinuity = started_ || (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY);
    started_ = false;
    const double captured = mediaSamplesFromNs(static_cast<double>(qpc100ns) * 100) - converted.delayFrames;
    for (uint32_t done = 0; done < converted.frames;) {
      packet.frames = std::min<uint32_t>(converted.frames - done, kChunkFrames);
      packet.samples = converted.samples ? converted.samples + static_cast<size_t>(done) * kChannels : nullptr;
      packet.capturedAt = captured + done;
      // Earlier parts of one device packet were complete earlier, too.
      packet.arrivedAt = arrived - (converted.frames - done - packet.frames);
      feed_.push(packet);
      packet.discontinuity = false;
      done += packet.frames;
    }
  }

  static constexpr uint32_t kChunkFrames = 2400;

  const StreamSpec spec_;
  const std::string name_;
  StreamFeed& feed_;
  DeviceEvents& events_;
  const HANDLE stop_;
  const HANDLE changed_;
  const HANDLE ready_;

  std::atomic<StreamState> state_{StreamState::Starting};
  std::atomic<uint32_t> failures_{0};
  std::atomic<long> lastError_{S_OK};
  std::atomic<int64_t> capturingSince_{0};

  // Capture thread only.
  ComPtr<IMMDeviceEnumerator> enumerator_;
  FormatConverter converter_;
  CaptureFormat captureFormat_;
  std::string openedId_;
  std::string openedName_;
  HWND window_ = nullptr;
  bool started_ = false;
  bool deviceChanged_ = false;

  std::thread thread_;
};

} // namespace

std::unique_ptr<CaptureStream> openWasapiStream(const StreamSpec& spec, const std::string& name, StreamFeed& feed,
                                                DeviceEvents& events)
{
  return std::make_unique<WasapiStream>(spec, name, feed, events);
}

} // namespace shard::audio::win

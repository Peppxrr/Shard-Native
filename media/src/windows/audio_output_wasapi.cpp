// WASAPI shared-mode, event-driven playback on the default device.
#include "audio_output.h"

#include "ff.h"

#include <windows.h>

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <atomic>
#include <mutex>
#include <thread>

namespace shard::media {

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kRate = 48000;
// Enough to ride out a scheduling hiccup next to a game, short enough that a
// seek or pause feels immediate.
constexpr REFERENCE_TIME kBuffer100ns = 40 * 10000;

std::string failure(const char* what, HRESULT result)
{
  char text[96];
  snprintf(text, sizeof text, "%s (0x%08lX)", what, static_cast<unsigned long>(result));
  return text;
}

class DefaultDeviceWatcher final
    : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
                                          IMMNotificationClient> {
public:
  explicit DefaultDeviceWatcher(HANDLE changed) : changed_(changed) {}
  IFACEMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override
  {
    if (flow == eRender && role == eConsole)
      SetEvent(changed_);
    return S_OK;
  }
  IFACEMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
  IFACEMETHODIMP OnDeviceAdded(LPCWSTR) override { return S_OK; }
  IFACEMETHODIMP OnDeviceRemoved(LPCWSTR) override { return S_OK; }
  IFACEMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
  HANDLE changed_;
};

// One thread owns every COM object. start() and stop() hand it a request and
// wait for the answer.
class WasapiOutput final : public AudioOutput {
public:
  explicit WasapiOutput(AudioOutputEvents events) : events_(std::move(events))
  {
    request_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    answered_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    buffer_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    changed_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    thread_ = std::thread([this] { run(); });
  }
  ~WasapiOutput() override
  {
    ask(Request::Quit);
    thread_.join();
    for (const HANDLE handle : {request_, answered_, buffer_, changed_})
      CloseHandle(handle);
  }
  bool start(std::string& error) override
  {
    if (ask(Request::Start))
      return true;
    error = error_;
    return false;
  }
  void stop() override { ask(Request::Stop); }

private:
  enum class Request { Start, Stop, Quit };

  bool ask(Request request)
  {
    std::lock_guard lock(callers_);
    requested_ = request;
    SetEvent(request_);
    WaitForSingleObject(answered_, INFINITE);
    return succeeded_;
  }

  void run()
  {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task = 0;
    const HANDLE priority = AvSetMmThreadCharacteristicsW(L"Audio", &task);
    for (bool quit = false; !quit;) {
      if (!running_) {
        // Nothing here runs periodically, so a paused player stays asleep.
        const HANDLE handles[] = {request_, changed_};
        if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
          close(); // reopened on the new device by the next start
          continue;
        }
        quit = answer();
        continue;
      }
      const HANDLE handles[] = {request_, changed_, buffer_};
      switch (WaitForMultipleObjects(3, handles, FALSE, 1000)) {
      case WAIT_OBJECT_0:
        quit = answer();
        break;
      case WAIT_OBJECT_0 + 1:
        ff::log("[media] default audio device changed");
        lose();
        break;
      case WAIT_OBJECT_0 + 2:
        if (!fill()) {
          ff::log("[media] " + error_);
          lose();
        }
        break;
      default: // a running device asks for data every 10 ms
        ff::log("[media] audio device stopped responding");
        lose();
        break;
      }
    }
    close();
    if (watching_)
      enumerator_->UnregisterEndpointNotificationCallback(watcher_.Get());
    watcher_.Reset();
    enumerator_.Reset();
    if (priority)
      AvRevertMmThreadCharacteristics(priority);
    if (SUCCEEDED(com))
      CoUninitialize();
    SetEvent(answered_);
  }

  // Returns true for Quit, which run() answers itself after cleaning up.
  bool answer()
  {
    const Request request = requested_;
    if (request != Request::Start && running_) {
      client_->Stop();
      client_->Reset();
      running_ = false;
    }
    if (request == Request::Quit)
      return true;
    succeeded_ = request == Request::Stop || running_ || begin();
    SetEvent(answered_);
    return false;
  }

  void lose()
  {
    running_ = false;
    close();
    events_.lost();
  }

  bool begin()
  {
    // A device that was lost while stopped only shows up when it is used.
    for (int attempt = 0; attempt < 2; attempt++) {
      if (!client_ && !open()) {
        close();
        return false;
      }
      ResetEvent(buffer_);
      if (fill()) {
        const HRESULT result = client_->Start();
        if (SUCCEEDED(result)) {
          running_ = true;
          return true;
        }
        error_ = failure("Could not start the audio device", result);
      }
      close();
    }
    return false;
  }

  bool open()
  {
    HRESULT result = S_OK;
    if (!enumerator_) {
      result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_));
      if (FAILED(result)) {
        error_ = failure("No audio service", result);
        return false;
      }
      watcher_ = Microsoft::WRL::Make<DefaultDeviceWatcher>(changed_);
      watching_ = SUCCEEDED(enumerator_->RegisterEndpointNotificationCallback(watcher_.Get()));
    }
    ResetEvent(changed_);
    ComPtr<IMMDevice> device;
    result = enumerator_->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(result)) {
      error_ = failure("No audio output device", result);
      return false;
    }
    result = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void**>(client_.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(result)) {
      WAVEFORMATEXTENSIBLE format{};
      format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
      format.Format.nChannels = 2;
      format.Format.nSamplesPerSec = kRate;
      format.Format.wBitsPerSample = 32;
      format.Format.nBlockAlign = 8;
      format.Format.nAvgBytesPerSec = kRate * 8;
      format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
      format.Samples.wValidBitsPerSample = 32;
      format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
      format.SubFormat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}}; // IEEE float
      // Windows converts to whatever format the device mixes in.
      result = client_->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                   AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                       AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                   kBuffer100ns, 0, &format.Format, nullptr);
    }
    if (SUCCEEDED(result))
      result = client_->SetEventHandle(buffer_);
    if (SUCCEEDED(result))
      result = client_->GetBufferSize(&bufferFrames_);
    if (SUCCEEDED(result))
      result = client_->GetService(IID_PPV_ARGS(&render_));
    if (SUCCEEDED(result))
      result = client_->GetService(IID_PPV_ARGS(&clock_));
    if (SUCCEEDED(result))
      result = clock_->GetFrequency(&frequency_);
    if (FAILED(result) || !frequency_) {
      error_ = failure("Could not open the audio device", result);
      return false;
    }
    return true;
  }

  void close()
  {
    clock_.Reset();
    render_.Reset();
    client_.Reset();
  }

  bool fill()
  {
    UINT32 padding = 0;
    HRESULT result = client_->GetCurrentPadding(&padding);
    if (SUCCEEDED(result) && padding < bufferFrames_) {
      BYTE* data = nullptr;
      const UINT32 frames = bufferFrames_ - padding;
      result = render_->GetBuffer(frames, &data);
      if (SUCCEEDED(result)) {
        events_.render(reinterpret_cast<float*>(data), static_cast<int>(frames));
        result = render_->ReleaseBuffer(frames, 0);
      }
    }
    UINT64 position = 0, qpc100ns = 0;
    if (SUCCEEDED(result) && running_ && clock_->GetPosition(&position, &qpc100ns) == S_OK) {
      // std::chrono::steady_clock is the same counter in other units.
      const double played = static_cast<double>(position) / static_cast<double>(frequency_) * kRate;
      events_.clock(static_cast<int64_t>(played), static_cast<int64_t>(qpc100ns / 10));
    }
    if (FAILED(result))
      error_ = failure("The audio device was lost", result);
    return SUCCEEDED(result);
  }

  AudioOutputEvents events_;
  std::thread thread_;
  std::mutex callers_;
  HANDLE request_ = nullptr, answered_ = nullptr, buffer_ = nullptr, changed_ = nullptr;
  std::atomic<Request> requested_{Request::Stop};
  // Written by the thread before it answers.
  bool succeeded_ = false;
  std::string error_;

  bool running_ = false;
  bool watching_ = false;
  UINT32 bufferFrames_ = 0;
  UINT64 frequency_ = 0;
  ComPtr<IMMDeviceEnumerator> enumerator_;
  ComPtr<DefaultDeviceWatcher> watcher_;
  ComPtr<IAudioClient> client_;
  ComPtr<IAudioRenderClient> render_;
  ComPtr<IAudioClock> clock_;
};

} // namespace

std::unique_ptr<AudioOutput> createAudioOutput(AudioOutputEvents events)
{
  return std::make_unique<WasapiOutput>(std::move(events));
}

} // namespace shard::media

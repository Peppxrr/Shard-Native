#include "platform/audio_output.h"

#include "platform/threads.h"
#include "platform/windows/win_util.h"

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <future>
#include <thread>

namespace shard::ui::platform {

namespace {

using Microsoft::WRL::ComPtr;

constexpr DWORD kRate = 48000;
constexpr REFERENCE_TIME kBuffer = 40 * 10000; // 40 ms

struct Failed {
  std::string message;
};

void check(HRESULT hr, const char* what)
{
  if (FAILED(hr))
    throw Failed{std::string(what) + ": " + windowsError(static_cast<DWORD>(hr))};
}

class WasapiOutput final : public AudioOutput {
public:
  WasapiOutput() : stop_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
  ~WasapiOutput() override { stop(); }

  bool play(SoundData sound, float gain, std::string& error) override
  {
    stop();
    ResetEvent(stop_.get());
    std::promise<std::string> started;
    auto result = started.get_future();
    playing_ = true;
    thread_ = std::thread([this, sound = std::move(sound), gain, &started] { run(*sound, gain, started); });
    error = result.get();
    return error.empty();
  }

  void stop() override
  {
    SetEvent(stop_.get());
    if (thread_.joinable())
      thread_.join();
  }

  bool playing() const override { return playing_; }

private:
  // Opens the default device anew for every sound, so it follows the user's
  // choice without listening for device changes.
  void run(const std::vector<float>& sound, float gain, std::promise<std::string>& started)
  {
    setThreadName("clip sound");
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    bool reported = false;
    try {
      ComPtr<IMMDeviceEnumerator> devices;
      check(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices)),
            "No audio service");
      ComPtr<IMMDevice> device;
      check(devices->GetDefaultAudioEndpoint(eRender, eConsole, &device), "No audio output");
      ComPtr<IAudioClient> client;
      check(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client), "The audio output is not available");
      WAVEFORMATEXTENSIBLE format{};
      format.Format = {WAVE_FORMAT_EXTENSIBLE, 2, kRate, kRate * 8, 8, 32, sizeof(format) - sizeof(WAVEFORMATEX)};
      format.Samples.wValidBitsPerSample = 32;
      format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
      format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
      check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                               AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                   AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                               kBuffer, 0, &format.Format, nullptr),
            "The audio output cannot be opened");
      const Handle ready(CreateEventW(nullptr, FALSE, FALSE, nullptr));
      check(client->SetEventHandle(ready.get()), "The audio output cannot be used");
      UINT32 capacity = 0;
      check(client->GetBufferSize(&capacity), "The audio output cannot be used");
      ComPtr<IAudioRenderClient> render;
      check(client->GetService(IID_PPV_ARGS(&render)), "The audio output cannot be used");

      size_t position = 0; // in samples
      const auto fill = [&] {
        UINT32 queued = 0;
        check(client->GetCurrentPadding(&queued), "The audio output is gone");
        const UINT32 frames = std::min(capacity - queued, static_cast<UINT32>((sound.size() - position) / 2));
        if (frames) {
          BYTE* data = nullptr;
          check(render->GetBuffer(frames, &data), "The audio output is gone");
          auto* out = reinterpret_cast<float*>(data);
          for (size_t i = 0; i < size_t{frames} * 2; ++i)
            out[i] = sound[position + i] * gain;
          position += size_t{frames} * 2;
          check(render->ReleaseBuffer(frames, 0), "The audio output is gone");
        }
        return queued + frames;
      };
      DWORD task = 0;
      const HANDLE priority = AvSetMmThreadCharacteristicsW(L"Audio", &task);
      fill();
      check(client->Start(), "The audio output cannot be started");
      reported = true;
      started.set_value({});
      const HANDLE events[] = {stop_.get(), ready.get()};
      // A device that vanishes never signals again, hence the timeout.
      while (WaitForMultipleObjects(2, events, FALSE, 1000) == WAIT_OBJECT_0 + 1 && fill() > 0) {
      }
      client->Stop();
      if (priority)
        AvRevertMmThreadCharacteristics(priority);
    } catch (const Failed& failure) {
      if (!reported)
        started.set_value(failure.message);
    }
    playing_ = false;
    if (com)
      CoUninitialize();
  }

  Handle stop_;
  std::atomic<bool> playing_{false};
  std::thread thread_;
};

} // namespace

std::unique_ptr<AudioOutput> createAudioOutput()
{
  return std::make_unique<WasapiOutput>();
}

} // namespace shard::ui::platform

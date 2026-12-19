// Plays a quiet sine on the default output device for the loopback test.
//
//   shard_audio_tone_a <Hz> <dBFS> <milliseconds>
//
// Prints "ONSET <microseconds>", the media clock time at which the device
// plays the first sample of the tone. Exits with 77 when the machine has no usable output.
#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>

using Microsoft::WRL::ComPtr;

namespace {

int play(double frequency, double level, int milliseconds)
{
  ComPtr<IMMDeviceEnumerator> enumerator;
  ComPtr<IMMDevice> device;
  ComPtr<IAudioClient> client;
  WAVEFORMATEX* format = nullptr;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
      FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
      FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))) ||
      FAILED(client->GetMixFormat(&format)))
    return 77;
  const int channels = format->nChannels;
  const double rate = format->nSamplesPerSec;
  if (format->wBitsPerSample != 32 || rate < 44100)
    return 77;

  const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  ComPtr<IAudioRenderClient> output;
  ComPtr<IAudioClock> clock;
  UINT32 capacity = 0;
  UINT64 clockRate = 0;
  if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 200 * 10000, 0, format, nullptr)) ||
      FAILED(client->SetEventHandle(ready)) || FAILED(client->GetBufferSize(&capacity)) ||
      FAILED(client->GetService(IID_PPV_ARGS(&output))) || FAILED(client->GetService(IID_PPV_ARGS(&clock))) ||
      FAILED(clock->GetFrequency(&clockRate)))
    return 77;

  const int64_t total = static_cast<int64_t>(rate * milliseconds / 1000);
  const double fade = rate * 0.005;
  // Silence first, so the captures run when the tone starts.
  const int64_t lead = static_cast<int64_t>(rate * 0.8);
  int64_t written = -lead;
  const auto fill = [&]() -> HRESULT {
    UINT32 queued = 0;
    HRESULT hr = client->GetCurrentPadding(&queued);
    const UINT32 frames = capacity - queued;
    BYTE* data = nullptr;
    if (FAILED(hr) || !frames || FAILED(hr = output->GetBuffer(frames, &data)))
      return hr;
    auto* samples = reinterpret_cast<float*>(data);
    for (UINT32 i = 0; i < frames; i++, written++) {
      const double edge = std::clamp(std::min<double>(static_cast<double>(written), static_cast<double>(total - written)) / fade, 0.0, 1.0);
      const double value = level * edge * std::sin(2 * std::numbers::pi * frequency * static_cast<double>(written) / rate);
      for (int channel = 0; channel < channels; channel++)
        samples[static_cast<int>(i) * channels + channel] = channel < 2 ? static_cast<float>(value) : 0;
    }
    return output->ReleaseBuffer(frames, 0);
  };

  if (FAILED(fill()) || FAILED(client->Start()))
    return 77;
  bool reported = false;
  while (written < total + capacity) {
    if (WaitForSingleObject(ready, 500) != WAIT_OBJECT_0 || FAILED(fill()))
      return 1;
    UINT64 position = 0, qpc100ns = 0;
    if (!reported && written > 0 && SUCCEEDED(clock->GetPosition(&position, &qpc100ns))) {
      const double played = static_cast<double>(position) / static_cast<double>(clockRate) - static_cast<double>(lead) / rate;
      std::printf("ONSET %lld\n", static_cast<long long>(static_cast<double>(qpc100ns) / 10 - played * 1e6));
      std::fflush(stdout);
      reported = true;
    }
  }
  client->Stop();
  return 0;
}

} // namespace

int main(int argc, char** argv)
{
  if (argc != 4 || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
    return 2;
  // Quiet and short, whatever the caller asks for.
  const double level = std::pow(10, std::min(std::atof(argv[2]), -30.0) / 20);
  return play(std::atof(argv[1]), level, std::clamp(std::atoi(argv[3]), 100, 5000));
}

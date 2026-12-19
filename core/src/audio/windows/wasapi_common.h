// Shared by the WASAPI implementation files.
#pragma once

#include "audio/capture_backend.h"

#include <windows.h>

#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace shard::audio::win {

using Microsoft::WRL::ComPtr;

std::string utf8(const wchar_t* text);
std::wstring wide(const std::string& text);
std::string hrText(HRESULT hr);
std::string deviceId(IMMDevice* device);
std::string deviceName(IMMDevice* device);

// The device a row means: "default" follows the same roles as OBS, console for
// output and communications for input.
HRESULT findDevice(IMMDeviceEnumerator* enumerator, bool input, const std::string& id, ComPtr<IMMDevice>& device);

// Tells streams that the default device changed or a device came back. One
// registration with Windows serves every stream of a backend.
class DeviceEvents {
public:
  DeviceEvents();
  ~DeviceEvents();
  DeviceEvents(const DeviceEvents&) = delete;
  DeviceEvents& operator=(const DeviceEvents&) = delete;

  // `event` is signalled for changes that concern the data flow direction.
  void add(EDataFlow flow, HANDLE event);
  void remove(HANDLE event);

private:
  struct Listeners;
  class Client;
  std::shared_ptr<Listeners> listeners_;
  ComPtr<IMMDeviceEnumerator> enumerator_;
  ComPtr<Client> client_;
};

std::unique_ptr<CaptureStream> openWasapiStream(const StreamSpec& spec, const std::string& name, StreamFeed& feed,
                                                DeviceEvents& events);

std::unique_ptr<SessionScanner> createSessionScanner(const std::string& deviceId, std::function<void()> onNewSession);

// Process list with creation times, which make a PID an identity. Creation
// times are remembered between calls, so a pass opens only new processes.
class ProcessSnapshot {
public:
  std::vector<AudioProcess> take();

private:
  std::vector<AudioProcess> previous_; // sorted by pid
};

} // namespace shard::audio::win

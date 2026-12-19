// Enumerates the shared-mode sessions of one output device for a filtered
// Desktop row (isolation_controller.h).
#include "audio/windows/wasapi_common.h"

#include <audiopolicy.h>
#include <wrl/implements.h>

namespace shard::audio::win {

namespace {

using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

// Windows may still be inside a callback when the registration is removed, so
// the listener is detached under a lock instead of relying on that.
class SessionWake : public RuntimeClass<RuntimeClassFlags<ClassicCom>, FtmBase, IAudioSessionNotification> {
public:
  explicit SessionWake(std::function<void()> wake) : wake_(std::move(wake)) {}

  STDMETHOD(OnSessionCreated)(IAudioSessionControl*) override
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (wake_)
      wake_();
    return S_OK;
  }

  void detach()
  {
    std::lock_guard<std::mutex> lock(mutex_);
    wake_ = nullptr;
  }

private:
  std::mutex mutex_;
  std::function<void()> wake_;
};

bool endpointGone(HRESULT hr)
{
  return hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == E_NOTFOUND || hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
}

class Scanner final : public SessionScanner {
public:
  Scanner(std::string deviceId, std::function<void()> onNewSession)
    : target_(std::move(deviceId)), onNewSession_(std::move(onNewSession))
  {
  }
  ~Scanner() override { release(); }

  SessionScan scan() override
  {
    SessionScan result;
    if (!enumerator_) {
      const HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_));
      if (FAILED(hr))
        return failed("device_enumerator", hr);
    }
    ComPtr<IMMDevice> device;
    HRESULT hr = findDevice(enumerator_.Get(), false, target_, device);
    DWORD state = 0;
    if (SUCCEEDED(hr))
      hr = device->GetState(&state);
    if (FAILED(hr))
      return gone("hr=" + hrText(hr));
    if (state != DEVICE_STATE_ACTIVE)
      return gone("device_state=" + std::to_string(state));

    result.endpointId = deviceId(device.Get());
    if (!manager_ || result.endpointId != endpointId_) {
      release();
      ComPtr<IAudioSessionManager2> manager;
      hr = device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                            reinterpret_cast<void**>(manager.GetAddressOf()));
      if (FAILED(hr))
        return endpointGone(hr) ? gone("hr=" + hrText(hr)) : failed("activate_session_manager", hr);
      // Session notifications are only delivered after an enumerator exists.
      ComPtr<IAudioSessionEnumerator> primer;
      manager->GetSessionEnumerator(&primer);
      ComPtr<SessionWake> wake = Microsoft::WRL::Make<SessionWake>(onNewSession_);
      if (wake && SUCCEEDED(manager->RegisterSessionNotification(wake.Get())))
        wake_ = wake;
      manager_ = manager;
      endpointId_ = result.endpointId;
      endpointName_ = deviceName(device.Get());
    }
    result.endpointName = endpointName_;
    result.notifications = wake_ != nullptr;

    ComPtr<IAudioSessionEnumerator> sessions;
    hr = manager_->GetSessionEnumerator(&sessions);
    int count = 0;
    if (SUCCEEDED(hr))
      hr = sessions->GetCount(&count);
    if (FAILED(hr))
      return endpointGone(hr) ? gone("hr=" + hrText(hr)) : failed("enumerate_sessions", hr);
    for (int i = 0; i < count; i++) {
      ComPtr<IAudioSessionControl> control;
      ComPtr<IAudioSessionControl2> control2;
      if (FAILED(sessions->GetSession(i, &control)) || FAILED(control.As(&control2)))
        continue;
      AudioSessionState sessionState = AudioSessionStateInactive;
      if (SUCCEEDED(control2->GetState(&sessionState)) && sessionState == AudioSessionStateExpired)
        continue;
      if (control2->IsSystemSoundsSession() == S_OK) {
        result.systemSounds = true;
        continue;
      }
      DWORD pid = 0;
      // AUDCLNT_S_NO_SINGLE_PROCESS still reports the creating process.
      if (SUCCEEDED(control2->GetProcessId(&pid)) && pid) {
        result.sessions.pids.push_back(pid);
        if (sessionState == AudioSessionStateActive)
          result.sessions.activePids.push_back(pid);
      }
    }
    result.sessions.available = true;
    result.status = SessionScan::Status::Available;
    return result;
  }

private:
  SessionScan gone(std::string reason)
  {
    release();
    SessionScan result;
    result.status = SessionScan::Status::EndpointGone;
    result.reason = std::move(reason);
    return result;
  }

  SessionScan failed(const std::string& stage, HRESULT hr)
  {
    release();
    SessionScan result;
    result.reason = "stage=" + stage + " hr=" + hrText(hr);
    return result;
  }

  void release()
  {
    if (wake_) {
      wake_->detach();
      if (manager_)
        manager_->UnregisterSessionNotification(wake_.Get());
    }
    wake_.Reset();
    manager_.Reset();
  }

  const std::string target_;
  const std::function<void()> onNewSession_;
  ComPtr<IMMDeviceEnumerator> enumerator_;
  ComPtr<IAudioSessionManager2> manager_;
  ComPtr<SessionWake> wake_;
  std::string endpointId_;
  std::string endpointName_;
};

} // namespace

std::unique_ptr<SessionScanner> createSessionScanner(const std::string& deviceId, std::function<void()> onNewSession)
{
  return std::make_unique<Scanner>(deviceId, std::move(onNewSession));
}

} // namespace shard::audio::win

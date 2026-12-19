// Windows.Graphics.Capture of one window or display.
//
// Surfaces always use BGRA8: Windows then tone-maps HDR desktops to SDR itself,
// and toggling HDR or moving a window between displays cannot change the format
// under a running session.
//
// Frames are polled from a free-threaded pool on the render thread, and the
// newest one is held and sampled directly. Compared with copying every frame in
// FrameArrived this saves a full-size copy per frame and a callback thread.

#include "capture/window_source.h"

#include "gpu/windows/d3d11_device.h"
#include "log.h"
#include "media/clock.h"

#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>

#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd = winrt::Windows::Graphics::DirectX;

namespace shard {

namespace {

// One surface is held by the compositor and one may be queued, so the third
// keeps the system from skipping frames while we hold ours.
constexpr int kPoolSurfaces = 3;

void ensureApartment()
{
  thread_local const bool initialized = [] {
    try {
      winrt::init_apartment(winrt::apartment_type::multi_threaded);
    } catch (const winrt::hresult_error&) {
      // The thread already has an apartment; WinRT capture objects are agile.
    }
    return true;
  }();
  (void)initialized;
}

bool sessionPropertyPresent(const wchar_t* name)
{
  try {
    return winrt::Windows::Foundation::Metadata::ApiInformation::IsPropertyPresent(
        L"Windows.Graphics.Capture.GraphicsCaptureSession", name);
  } catch (const winrt::hresult_error&) {
    return false;
  }
}

// Windows draws a yellow border around captured windows unless the app asked
// for borderless capture. Desktop apps are granted it without a prompt.
bool borderlessAllowed()
{
  static const bool allowed = [] {
    if (!sessionPropertyPresent(L"IsBorderRequired"))
      return false;
    try {
      wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
      return true;
    } catch (const winrt::hresult_error& error) {
      logFormat("[wgc][warn] borderless access failed (0x%08X)", static_cast<unsigned>(error.code()));
      return false;
    }
  }();
  return allowed;
}

struct Target {
  HWND window = nullptr;
  HMONITOR display = nullptr;
  explicit operator bool() const { return window || display; }
  bool operator==(const Target&) const = default;
};

struct Session {
  Target target;
  wgc::GraphicsCaptureItem item{nullptr};
  wgd::Direct3D11::IDirect3DDevice device{nullptr};
  wgc::Direct3D11CaptureFramePool pool{nullptr};
  wgc::GraphicsCaptureSession session{nullptr};
  winrt::event_token closedToken{};
  winrt::Windows::Graphics::SizeInt32 poolSize{};
  std::atomic<bool> closed{false};

  ~Session()
  {
    // Close() may throw when the device is gone; the objects are released
    // either way.
    try {
      if (item)
        item.Closed(closedToken);
    } catch (const winrt::hresult_error&) {
    }
    try {
      if (session)
        session.Close();
    } catch (const winrt::hresult_error&) {
    }
    try {
      if (pool)
        pool.Close();
    } catch (const winrt::hresult_error&) {
    }
  }
};

std::shared_ptr<Session> startSession(ID3D11Device* device, const Target& target)
{
  ensureApartment();
  auto result = std::make_shared<Session>();
  result->target = target;
  const char* step = "item";
  try {
    const auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    const auto itemId = winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>();
    winrt::check_hresult(target.window
                             ? interop->CreateForWindow(target.window, itemId, winrt::put_abi(result->item))
                             : interop->CreateForMonitor(target.display, itemId, winrt::put_abi(result->item)));
    step = "device";
    ComPtr<IDXGIDevice> dxgi;
    winrt::check_hresult(device->QueryInterface(IID_PPV_ARGS(&dxgi)));
    winrt::com_ptr<::IInspectable> inspectable;
    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), inspectable.put()));
    result->device = inspectable.as<wgd::Direct3D11::IDirect3DDevice>();
    step = "pool";
    result->poolSize = result->item.Size();
    if (result->poolSize.Width <= 0 || result->poolSize.Height <= 0)
      return nullptr; // a window that is still being created or is minimized
    result->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
        result->device, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, kPoolSurfaces, result->poolSize);
    step = "session";
    result->session = result->pool.CreateCaptureSession(result->item);
    if (borderlessAllowed())
      result->session.IsBorderRequired(false);
    static const bool cursorToggle = sessionPropertyPresent(L"IsCursorCaptureEnabled");
    if (cursorToggle)
      result->session.IsCursorCaptureEnabled(true);
    result->closedToken = result->item.Closed(
        [weak = std::weak_ptr<Session>(result)](const auto&, const auto&) {
          if (const auto session = weak.lock())
            session->closed.store(true);
        });
    step = "start";
    result->session.StartCapture();
    return result;
  } catch (const winrt::hresult_error& error) {
    logFormat("[wgc][warn] capture of %s failed at %s (0x%08X)", target.window ? "window" : "display", step,
              static_cast<unsigned>(error.code()));
    return nullptr;
  }
}

class WgcSource final : public WindowSource {
public:
  explicit WgcSource(gpu::D3D11Device& device) : device_(device.device()) {}

  ~WgcSource() override { replace(nullptr); }

  CaptureSize size() const override
  {
    const uint64_t packed = size_.load();
    return {static_cast<uint32_t>(packed >> 32), static_cast<uint32_t>(packed)};
  }

  void captureWindow(uintptr_t window) override { capture({reinterpret_cast<HWND>(window), nullptr}); }
  void captureDisplay(uintptr_t display) override { capture({nullptr, reinterpret_cast<HMONITOR>(display)}); }

  void restart() override
  {
    if (visible_ && target_)
      replace(startSession(device_, target_));
  }

  uintptr_t capturedWindow() const override
  {
    std::lock_guard<std::mutex> lock(mutex_);
    return session_ && !session_->closed.load() ? reinterpret_cast<uintptr_t>(session_->target.window) : 0;
  }

  void setVisible(bool visible) override
  {
    if (visible_ == visible)
      return;
    visible_ = visible;
    if (visible)
      restart();
    else
      replace(nullptr);
  }

  void renderTick(int64_t) override
  {
    std::unique_lock<std::mutex> lock(mutex_, std::try_to_lock);
    if (!lock)
      return; // the session is being replaced
    if (frameSession_ != session_)
      dropFrame();
    if (!session_ || session_->closed.load()) {
      dropFrame();
      return;
    }
    try {
      wgc::Direct3D11CaptureFrame newest{nullptr};
      while (auto frame = session_->pool.TryGetNextFrame())
        newest = std::move(frame);
      if (!newest)
        return;
      const auto content = newest.ContentSize();
      if (content.Width <= 0 || content.Height <= 0)
        return;
      if (content.Width != session_->poolSize.Width || content.Height != session_->poolSize.Height) {
        // Resized: this surface still has the old size, so the picture is
        // either cut off or surrounded by stale pixels. Keep showing the
        // previous frame until one with the new size arrives.
        newest = nullptr;
        views_.clear();
        session_->pool.Recreate(session_->device, wgd::DirectXPixelFormat::B8G8R8A8UIntNormalized, kPoolSurfaces,
                                content);
        session_->poolSize = content;
        return;
      }
      adopt(std::move(newest));
    } catch (const winrt::hresult_error& error) {
      // Typically the device or the captured window went away.
      logFormat("[wgc][warn] frame failed (0x%08X)", static_cast<unsigned>(error.code()));
      session_->closed.store(true);
      dropFrame();
    }
  }

  bool acquire(SourceFrame& frame) override
  {
    if (!view_)
      return false;
    frame = {};
    frame.texture.handle = view_.Get();
    const CaptureSize current = size();
    frame.width = current.width;
    frame.height = current.height;
    frame.serial = serial_;
    frame.captureUs = captureUs_;
    return true;
  }

  void releaseGpu() override { dropFrame(); }

private:
  // ---- control
  void capture(const Target& target)
  {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (target == target_ && session_ && !session_->closed.load())
        return;
    }
    target_ = target;
    replace(visible_ && target ? startSession(device_, target) : nullptr);
  }

  void replace(std::shared_ptr<Session> next)
  {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      session_.swap(next);
      size_.store(0); // published again with the new session's first frame
    }
    // `next` is now the old session and closes here, outside the lock, unless
    // the render thread still holds one of its frames.
  }

  // ---- render thread
  void adopt(wgc::Direct3D11CaptureFrame frame)
  {
    const auto access =
        frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    ComPtr<ID3D11Texture2D> texture;
    winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&texture)));
    ComPtr<ID3D11ShaderResourceView> view;
    for (const auto& entry : views_)
      if (entry.texture == texture)
        view = entry.view;
    if (!view) {
      if (views_.size() >= kPoolSurfaces)
        views_.clear();
      winrt::check_hresult(device_->CreateShaderResourceView(texture.Get(), nullptr, &view));
      views_.push_back({texture, view});
    }
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    view_ = std::move(view);
    frame_ = std::move(frame); // returns the previous surface to the pool
    frameSession_ = session_;
    captureUs_ = mediaUsFromQpc100ns(frame_.SystemRelativeTime().count());
    ++serial_;
    size_.store(static_cast<uint64_t>(desc.Width) << 32 | desc.Height);
  }

  void dropFrame()
  {
    view_.Reset();
    views_.clear();
    frame_ = nullptr;
    frameSession_.reset();
    size_.store(0);
  }

  struct View {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
  };

  ID3D11Device5* device_;

  // Control thread only.
  Target target_;
  bool visible_ = true;

  mutable std::mutex mutex_;
  std::shared_ptr<Session> session_;

  std::atomic<uint64_t> size_{0}; // width << 32 | height

  // Render thread only.
  std::shared_ptr<Session> frameSession_;
  wgc::Direct3D11CaptureFrame frame_{nullptr};
  ComPtr<ID3D11ShaderResourceView> view_;
  std::vector<View> views_;
  uint64_t serial_ = 0;
  int64_t captureUs_ = 0;
};

} // namespace

std::unique_ptr<WindowSource> WindowSource::create(gpu::Device& device)
{
  ensureApartment();
  if (!wgc::GraphicsCaptureSession::IsSupported()) {
    logLine("[wgc][error] Windows.Graphics.Capture is not supported");
    return nullptr;
  }
  return std::make_unique<WgcSource>(gpu::d3d11(device));
}

} // namespace shard

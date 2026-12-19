// Device, swap chain and frame pacing for the Direct3D 11 backend.
#include "render/gl3/gl_renderer.h"
#include "render/recorder.h"
#include "render/renderer.h"
#include "render/windows/d3d11_backend.h"

#include <SDL3/SDL_video.h>

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Log.h>

#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <chrono>
#include <cstring>

namespace shard::ui {

namespace {

constexpr UINT kSwapChainFlags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

std::string utf8(const wchar_t* text)
{
  std::string out(static_cast<size_t>(std::max(0, WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr) - 1)), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), static_cast<int>(out.size()), nullptr, nullptr);
  return out;
}

HWND handleOf(SDL_Window* window)
{
  return window ? static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr)) : nullptr;
}

bool deviceGone(HRESULT hr)
{
  return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG ||
         hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

// The GPU whose output the window is on: presenting from another one copies
// every frame across the bus.
ComPtr<IDXGIAdapter1> adapterFor(HWND window)
{
  ComPtr<IDXGIFactory1> factory;
  if (!window || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
    return nullptr;
  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY);
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT a = 0; factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) == S_OK; ++a) {
    ComPtr<IDXGIOutput> output;
    for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) == S_OK; ++o) {
      DXGI_OUTPUT_DESC desc;
      if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor)
        return adapter;
    }
  }
  return nullptr;
}

bool sameAdapter(const LUID& a, const LUID& b)
{
  return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

class D3D11Renderer;

// The device and everything uploaded to it, for all windows.
class Device {
public:
  // Presents fastest on the GPU that `home` is shown by; the other windows may
  // be on any monitor.
  Device(HWND home, bool software) : recorder(backend), home_(home), software_(software)
  {
    backend.needDevice = [this] { return ensure(); };
  }

  bool ensure()
  {
    if (device)
      return true;
    std::string error;
    if (create(error))
      return true;
    complain(error);
    return false;
  }

  bool create(std::string& error)
  {
    if (createDevice(error) && backend.attach(device.Get(), error))
      return true;
    destroy();
    return false;
  }

  void complain(const std::string& error)
  {
    if (error != lastError_)
      Rml::Log::Message(Rml::Log::LT_ERROR, "Graphics device: %s", error.c_str());
    lastError_ = error;
  }

  // Everybody lets go of it, whether it still works or not.
  void release();
  void destroy();

  // Once no window has anything on it.
  void releaseUnused();

  void lost(HRESULT hr)
  {
    if (deviceGone(hr)) {
      const HRESULT reason = device->GetDeviceRemovedReason();
      Rml::Log::Message(Rml::Log::LT_WARNING, "Graphics device lost (0x%08lx), starting over.", static_cast<unsigned long>(reason));
    } else {
      Rml::Log::Message(Rml::Log::LT_WARNING, "Presenting failed (0x%08lx), starting over.", static_cast<unsigned long>(hr));
    }
    release();
  }

  // The main window may have moved to a monitor on another GPU.
  void displayChanged()
  {
    if (!device || !home_ || software_)
      return;
    DXGI_ADAPTER_DESC1 desc;
    if (const auto best = adapterFor(home_); best && SUCCEEDED(best->GetDesc1(&desc)) && !sameAdapter(desc.AdapterLuid, luid_))
      release();
  }

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<ID3D11Multithread> multithread;
  D3D11Backend backend;
  FrameRecorder recorder;
  std::vector<D3D11Renderer*> windows;
  std::string adapter;

private:
  bool createDevice(std::string& error)
  {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    auto attempt = [&](IDXGIAdapter* on, D3D_DRIVER_TYPE type, UINT flags) {
      return SUCCEEDED(D3D11CreateDevice(on, type, nullptr, flags, levels, 2, D3D11_SDK_VERSION, device.ReleaseAndGetAddressOf(),
                                         nullptr, context.ReleaseAndGetAddressOf()));
    };
    const UINT base = D3D11_CREATE_DEVICE_BGRA_SUPPORT, video = base | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    bool ok = false;
    if (!software_) {
      if (const auto best = adapterFor(home_))
        ok = attempt(best.Get(), D3D_DRIVER_TYPE_UNKNOWN, video) || attempt(best.Get(), D3D_DRIVER_TYPE_UNKNOWN, base);
      ok = ok || attempt(nullptr, D3D_DRIVER_TYPE_HARDWARE, video) || attempt(nullptr, D3D_DRIVER_TYPE_HARDWARE, base);
    }
    // Remote sessions and broken drivers still get a window.
    if (!ok && !attempt(nullptr, D3D_DRIVER_TYPE_WARP, base)) {
      error = "no Direct3D 11 device";
      return false;
    }
    if (FAILED(context.As(&multithread))) {
      error = "Direct3D 11.4 is not available";
      return false;
    }
    multithread->SetMultithreadProtected(TRUE);

    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> used;
    DXGI_ADAPTER_DESC desc;
    if (SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&used)) && SUCCEEDED(used->GetDesc(&desc))) {
      luid_ = desc.AdapterLuid;
      adapter = utf8(desc.Description);
    }
    return true;
  }

  HWND home_;
  bool software_;
  LUID luid_ = {};
  std::string lastError_;
};

class D3D11Renderer final : public Renderer {
public:
  D3D11Renderer(std::shared_ptr<Device> device, const RendererOptions& options)
      : gpu_(std::move(device)), window_(handleOf(options.window)), width_(std::max(1, options.width)),
        height_(std::max(1, options.height)), background_(options.background)
  {
    gpu_->windows.push_back(this);
  }

  ~D3D11Renderer() override
  {
    std::erase(gpu_->windows, this);
    destroySurface();
    if (gpu_->windows.empty())
      gpu_->destroy(); // RmlUi has shut down
    else
      gpu_->releaseUnused();
  }

  std::unique_ptr<Renderer> createSibling(const RendererOptions& options, std::string& error) override
  {
    auto sibling = std::make_unique<D3D11Renderer>(gpu_, options);
    return sibling->create(error) ? std::move(sibling) : nullptr;
  }

  bool create(std::string& error)
  {
    if (!gpu_->device && !gpu_->create(error))
      return false;
    if (window_ && !swapChain_ && !createSwapChain(error)) {
      destroySurface();
      return false;
    }
    ready_ = true;
    return true;
  }

  Rml::RenderInterface& rml() override { return gpu_->recorder; }

  void resize(int width, int height) override
  {
    width = std::max(1, width);
    height = std::max(1, height);
    if (width == width_ && height == height_)
      return;
    width_ = width;
    height_ = height;
    offscreen_.Reset();
    if (swapChain_) {
      const HRESULT hr = swapChain_->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height), DXGI_FORMAT_UNKNOWN, kSwapChainFlags);
      if (FAILED(hr))
        gpu_->release();
    }
    resized_ = true;
    history_.valid = false;
  }

  void setBackground(Rml::Colourb color) override
  {
    background_ = color;
    applyBackground();
    history_.valid = false;
  }

  bool waitForFrame() override
  {
    // The wait consumes a count that only Present() gives back, so it must not
    // be repeated for a frame that turned out unchanged.
    if (waitable_ && mustWait_) {
      WaitForSingleObjectEx(waitable_, 100, FALSE);
      mustWait_ = false;
    }
    return true;
  }

  void beginFrame() override
  {
    if (std::string error; !hasDevice() && !create(error))
      gpu_->complain(error);
    gpu_->recorder.begin(history_);
  }

  FrameResult endFrame(bool force) override
  {
    FrameRecorder& recorder = gpu_->recorder;
    if (!hasDevice()) {
      recorder.end(false);
      return FrameResult::Skipped;
    }
    if (!force && !recorder.changed()) {
      recorder.end(false);
      ++stats_.framesUnchanged;
      return FrameResult::Unchanged;
    }

    ComPtr<ID3D11Texture2D> target;
    HRESULT hr = S_OK;
    if (swapChain_) {
      hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&target));
    } else {
      if (!offscreen_) {
        const CD3D11_TEXTURE2D_DESC desc(kFormat, static_cast<UINT>(width_), static_cast<UINT>(height_), 1, 1,
                                         D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
        hr = gpu_->device->CreateTexture2D(&desc, nullptr, &offscreen_);
      }
      target = offscreen_;
    }
    if (FAILED(hr)) {
      recorder.end(false);
      gpu_->lost(hr);
      return FrameResult::Skipped;
    }

    const auto start = std::chrono::steady_clock::now();
    // Decoder threads share this context. One lock for the whole frame is also
    // cheaper than one per call.
    gpu_->multithread->Enter();
    gpu_->backend.beginFrame(target.Get(), width_, height_, background_);
    recorder.replay();
    gpu_->backend.endFrame();
    gpu_->multithread->Leave();
    target.Reset();
    recorder.end(true);
    stats_.replayMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

    if (swapChain_) {
      // While an edge is being dragged the new size should be on screen as
      // soon as possible, not at the refresh after the next one.
      hr = swapChain_->Present(resized_ ? 0 : 1, 0);
      resized_ = false;
      mustWait_ = true;
      if (FAILED(hr)) {
        gpu_->lost(hr);
        return FrameResult::Skipped;
      }
    }
    ++stats_.framesPresented;
    return FrameResult::Presented;
  }

  bool readPixels(PixelImage& out) override
  {
    if (!offscreen_)
      return false;
    CD3D11_TEXTURE2D_DESC desc(kFormat, static_cast<UINT>(width_), static_cast<UINT>(height_), 1, 1, 0, D3D11_USAGE_STAGING,
                               D3D11_CPU_ACCESS_READ);
    ID3D11DeviceContext* context = gpu_->context.Get();
    ComPtr<ID3D11Texture2D> staging;
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(gpu_->device->CreateTexture2D(&desc, nullptr, &staging)))
      return false;
    context->CopyResource(staging.Get(), offscreen_.Get());
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
      return false;
    out.width = width_;
    out.height = height_;
    const size_t stride = static_cast<size_t>(width_) * 4;
    out.rgba.resize(stride * static_cast<size_t>(height_));
    for (size_t y = 0; y < static_cast<size_t>(height_); ++y)
      std::memcpy(out.rgba.data() + y * stride, static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch, stride);
    context->Unmap(staging.Get(), 0);
    return true;
  }

  media::GpuContext gpuContext() override
  {
    media::GpuContext gpu;
    if (gpu_->ensure())
      gpu.d3d11Device = gpu_->device.Get();
    return gpu;
  }

  void trim() override
  {
    if (!gpu_->device)
      return;
    gpu_->backend.trimTargets();
    ComPtr<IDXGIDevice3> dxgi;
    if (SUCCEEDED(gpu_->device.As(&dxgi)))
      dxgi->Trim();
  }

  void releaseDevice() override
  {
    destroySurface();
    gpu_->releaseUnused();
  }

  bool hasDevice() const override { return ready_ && gpu_->device; }
  void onDeviceLost(std::function<void()> callback) override { lostCallbacks_.push_back(std::move(callback)); }

  void displayChanged() override { gpu_->displayChanged(); }

  RenderStats stats() const override
  {
    RenderStats s = stats_;
    s.api = "Direct3D 11";
    s.adapter = gpu_->adapter;
    s.commands = history_.count;
    s.layerBytes = gpu_->backend.layerBytes();
    s.textureBytes = gpu_->backend.textureBytes();
    s.geometryBytes = gpu_->backend.geometryBytes();
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter3> adapter3;
    DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
    if (gpu_->device && SUCCEEDED(gpu_->device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter.As(&adapter3)) &&
        SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
      s.dedicatedBytes = info.CurrentUsage;
    return s;
  }

  // For Device.
  void deviceLost()
  {
    for (const auto& callback : lostCallbacks_)
      callback();
  }
  void destroySurface()
  {
    offscreen_.Reset();
    swapChain_.Reset();
    if (waitable_)
      CloseHandle(waitable_);
    waitable_ = nullptr;
    mustWait_ = ready_ = history_.valid = false;
    // Swap chains are destroyed lazily; a second one for the same window fails
    // while the first is pending.
    if (window_ && gpu_->context) {
      gpu_->context->ClearState();
      gpu_->context->Flush();
    }
  }

private:
  bool createSwapChain(std::string& error)
  {
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGISwapChain1> chain;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = static_cast<UINT>(width_);
    desc.Height = static_cast<UINT>(height_);
    desc.Format = kFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
    desc.BufferCount = 2;
    // Never stretch: between a window size and the frame for it, the new area
    // shows the background colour.
    desc.Scaling = DXGI_SCALING_NONE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = kSwapChainFlags;
    if (FAILED(gpu_->device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateSwapChainForHwnd(gpu_->device.Get(), window_, &desc, nullptr, nullptr, &chain)) ||
        FAILED(chain.As(&swapChain_))) {
      error = "cannot create the swap chain";
      return false;
    }
    factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    swapChain_->SetMaximumFrameLatency(1);
    waitable_ = swapChain_->GetFrameLatencyWaitableObject();
    mustWait_ = true;
    applyBackground();
    return true;
  }

  void applyBackground()
  {
    const DXGI_RGBA c = {static_cast<float>(background_.red) / 255.f, static_cast<float>(background_.green) / 255.f,
                         static_cast<float>(background_.blue) / 255.f, 1.f};
    if (swapChain_)
      swapChain_->SetBackgroundColor(&c);
  }

  std::shared_ptr<Device> gpu_;
  HWND window_;
  int width_, height_;
  Rml::Colourb background_;

  ComPtr<IDXGISwapChain2> swapChain_;
  ComPtr<ID3D11Texture2D> offscreen_;
  HANDLE waitable_ = nullptr;
  bool ready_ = false; // has what it needs on the device
  bool mustWait_ = false, resized_ = false;
  FrameRecorder::History history_;
  std::vector<std::function<void()>> lostCallbacks_;
  RenderStats stats_;
};

void Device::release()
{
  if (!device)
    return;
  for (D3D11Renderer* window : windows)
    window->deviceLost();
  Rml::ReleaseCompiledGeometry(&recorder);
  Rml::ReleaseTextures(&recorder);
  destroy();
}

void Device::releaseUnused()
{
  if (std::none_of(windows.begin(), windows.end(), [](const D3D11Renderer* w) { return w->hasDevice(); }))
    release();
}

void Device::destroy()
{
  backend.detach();
  for (D3D11Renderer* window : windows)
    window->destroySurface();
  multithread.Reset();
  if (context) {
    context->ClearState();
    context->Flush();
  }
  context.Reset();
  device.Reset();
}

} // namespace

// Windows has no software renderer for OpenGL that could be relied on.
bool Renderer::preparesOpenGl(const RendererOptions& options) { return options.opengl && !options.software && prepareOpenGl(); }

std::unique_ptr<Renderer> Renderer::create(const RendererOptions& options, std::string& error)
{
  if (options.opengl && !options.software)
    return createGlRenderer(options, error);
  auto renderer = std::make_unique<D3D11Renderer>(std::make_shared<Device>(handleOf(options.window), options.software), options);
  return renderer->create(error) ? std::move(renderer) : nullptr;
}

} // namespace shard::ui

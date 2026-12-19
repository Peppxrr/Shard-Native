#include "hw_device.h"

// Before FFmpeg's header, which would include it as C.
#include <d3d11.h>

#include <d3d10.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

extern "C" {
#include <libavutil/hwcontext_d3d11va.h>
}

#include <cstring>

namespace shard::media::hw {

using Microsoft::WRL::ComPtr;

namespace {

std::string narrow(const wchar_t* text)
{
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string result(size > 0 ? static_cast<size_t>(size - 1) : 0, '\0');
  if (size > 1)
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), size, nullptr, nullptr);
  return result;
}

std::string vendorName(UINT id)
{
  switch (id) {
  case 0x10de: return "nvidia";
  case 0x1002:
  case 0x1022: return "amd";
  case 0x8086: return "intel";
  default: return "";
  }
}

int64_t packLuid(const LUID& luid) { return (static_cast<int64_t>(luid.HighPart) << 32) | luid.LowPart; }

// Decoding runs on the player's thread while the renderer draws, so every call
// on the shared immediate context has to be serialised by the runtime.
void protectContext(ID3D11Device* device)
{
  ComPtr<ID3D10Multithread> threads;
  if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&threads))))
    threads->SetMultithreadProtected(TRUE);
}

ff::BufferRef wrap(ID3D11Device* device, std::string& error)
{
  ComPtr<ID3D11VideoDevice> video;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&video)))) {
    error = "The GPU device cannot decode video";
    return {};
  }
  protectContext(device);
  ff::BufferRef ref(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA));
  if (!ref) {
    error = "Out of memory";
    return {};
  }
  auto* context = reinterpret_cast<AVHWDeviceContext*>(ref.get()->data);
  auto* d3d = static_cast<AVD3D11VADeviceContext*>(context->hwctx);
  device->AddRef(); // released with the device context
  d3d->device = device;
  if (const int result = av_hwdevice_ctx_init(ref.get()); result < 0) {
    error = "Hardware decoding is not available: " + ff::errorText(result);
    return {};
  }
  return ref;
}

} // namespace

std::vector<Adapter> adapters()
{
  std::vector<Adapter> result;
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
    return result;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; i++) {
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
      continue;
    result.push_back({vendorName(desc.VendorId), narrow(desc.Description), packLuid(desc.AdapterLuid)});
  }
  return result;
}

ff::BufferRef wrapDevice(const GpuContext& gpu, std::string& error)
{
  if (!gpu.d3d11Device) {
    error = "No GPU device";
    return {};
  }
  return wrap(static_cast<ID3D11Device*>(gpu.d3d11Device), error);
}

ff::BufferRef createDevice(const Adapter& wanted, std::string& error)
{
  ComPtr<IDXGIFactory1> factory;
  ComPtr<IDXGIAdapter1> adapter;
  if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; i++) {
      DXGI_ADAPTER_DESC1 desc{};
      if (SUCCEEDED(adapter->GetDesc1(&desc)) && packLuid(desc.AdapterLuid) == wanted.id)
        break;
      adapter.Reset();
    }
  }
  if (!adapter) {
    error = "The GPU is no longer available";
    return {};
  }
  ComPtr<ID3D11Device> device;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  const HRESULT result =
      D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                        D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels,
                        ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, nullptr, nullptr);
  if (FAILED(result)) {
    char text[64];
    snprintf(text, sizeof text, "Could not create a GPU device (0x%08lX)", static_cast<unsigned long>(result));
    error = text;
    return {};
  }
  return wrap(device.Get(), error);
}

AVPixelFormat pixelFormat(const ff::BufferRef&) { return AV_PIX_FMT_D3D11; }
const char* deviceName(const ff::BufferRef&) { return "d3d11va"; }

void preparePool(AVHWFramesContext* pool, bool sampled)
{
  auto* d3d = static_cast<AVD3D11VAFramesContext*>(pool->hwctx);
  d3d->BindFlags |= D3D11_BIND_DECODER;
  if (sampled)
    d3d->BindFlags |= D3D11_BIND_SHADER_RESOURCE;
}

bool exportFrame(const std::shared_ptr<AVFrame>& frame, VideoFrame& out)
{
  if (frame->format != AV_PIX_FMT_D3D11 || !frame->hw_frames_ctx)
    return false;
  const auto* pool = reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data);
  if (pool->sw_format != AV_PIX_FMT_NV12 && pool->sw_format != AV_PIX_FMT_P010)
    return false;
  out.format = pool->sw_format == AV_PIX_FMT_P010 ? FrameFormat::P010 : FrameFormat::Nv12;
  out.texture = frame->data[0];
  out.arraySlice = static_cast<uint32_t>(reinterpret_cast<intptr_t>(frame->data[1]));
  out.hold = frame;
  return true;
}

} // namespace shard::media::hw

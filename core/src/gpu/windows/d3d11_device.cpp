#include "gpu/windows/d3d11_device.h"

#include "log.h"

#include <windows.h>
#include <winternl.h> // NTSTATUS for d3dkmthk.h
#include <d3dkmthk.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <atomic>

using Microsoft::WRL::ComPtr;

namespace shard::gpu {

namespace {

// The value OBS uses (GPU_PRIORITY_VAL). SetGPUThreadPriority accepts -7..7.
constexpr INT kGpuThreadPriority = 7;
constexpr UINT kIntelVendorId = 0x8086;

// Ask the GPU scheduler to run Shard's small composition and encode work ahead
// of a game that saturates the GPU. Same calls and rules as OBS
// (libobs-d3d11/d3d11-subsystem.cpp):
//  - REALTIME needs administrator rights and deadlocks with hardware-
//    accelerated GPU scheduling on some drivers, so HAGS gets HIGH;
//  - Intel GPUs are skipped, as in OBS.
// Both calls fail harmlessly for a normal user; Recording priority runs the
// core elevated so that they succeed.
PriorityResult raisePriority(ID3D11Device* device, const GraphicsAdapterInfo& adapter)
{
  if (adapter.vendorId == kIntelVendorId)
    return PriorityResult::Unknown;
  ComPtr<IDXGIDevice> dxgi;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi))))
    return PriorityResult::Failed;
  const bool hags = hagsEnabled(adapter.luid).value_or(false);
  const NTSTATUS status = D3DKMTSetProcessSchedulingPriorityClass(
      GetCurrentProcess(), hags ? D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH : D3DKMT_SCHEDULINGPRIORITYCLASS_REALTIME);
  if (status != 0) {
    logFormat("[gpu][info] scheduling priority not raised (status 0x%08lX, hags=%s)", static_cast<unsigned long>(status),
              hags ? "on" : "off");
    return PriorityResult::Failed;
  }
  if (const HRESULT hr = dxgi->SetGPUThreadPriority(kGpuThreadPriority); FAILED(hr)) {
    logFormat("[gpu][info] thread priority not raised (0x%08lX)", static_cast<unsigned long>(hr));
    return PriorityResult::Failed;
  }
  logFormat("[gpu][info] priority raised (%s, hags=%s)", hags ? "high" : "realtime", hags ? "on" : "off");
  return PriorityResult::Success;
}

class DeviceImpl final : public D3D11Device {
public:
  DeviceImpl(const GraphicsAdapterInfo& adapter, ComPtr<ID3D11Device5> device, ComPtr<ID3D11DeviceContext4> context)
      : adapter_(adapter), device_(std::move(device)), context_(std::move(context)),
        priority_(raisePriority(device_.Get(), adapter_))
  {
  }

  ~DeviceImpl() override
  {
    context_->ClearState();
    context_->Flush();
  }

  const GraphicsAdapterInfo& adapter() const override { return adapter_; }
  PriorityResult gpuPriority() const override { return priority_; }
  bool lost() const override { return FAILED(device_->GetDeviceRemovedReason()); }
  ID3D11Device5* device() const override { return device_.Get(); }
  ID3D11DeviceContext4* context() const override { return context_.Get(); }

private:
  GraphicsAdapterInfo adapter_;
  ComPtr<ID3D11Device5> device_;
  ComPtr<ID3D11DeviceContext4> context_;
  PriorityResult priority_;
};

std::string hresultError(const char* what, HRESULT hr)
{
  char text[128];
  snprintf(text, sizeof(text), "%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
  return text;
}

} // namespace

std::unique_ptr<Device> Device::create(const GraphicsAdapterInfo& adapter, std::string& error)
{
  ComPtr<IDXGIFactory4> factory;
  HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
  if (FAILED(hr)) {
    error = hresultError("CreateDXGIFactory1", hr);
    return nullptr;
  }
  // The LUID names the adapter even when an index shifted because a GPU was
  // added, removed or reordered since selection.
  ComPtr<IDXGIAdapter1> dxgiAdapter;
  LUID luid{static_cast<DWORD>(adapter.luid & 0xffffffffu), static_cast<LONG>(adapter.luid >> 32)};
  if (!adapter.luid || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&dxgiAdapter)))) {
    hr = factory->EnumAdapters1(adapter.index, &dxgiAdapter);
    if (FAILED(hr)) {
      error = hresultError("EnumAdapters1", hr);
      return nullptr;
    }
  }

  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  // VIDEO_SUPPORT lets FFmpeg share this device with the hardware encoders;
  // BGRA_SUPPORT is required by Windows.Graphics.Capture.
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
  hr = D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, ARRAYSIZE(levels),
                         D3D11_SDK_VERSION, &device, nullptr, &context);
  if (FAILED(hr)) {
    // Software adapters (WARP, remote sessions) have no video support.
    flags &= ~static_cast<UINT>(D3D11_CREATE_DEVICE_VIDEO_SUPPORT);
    hr = D3D11CreateDevice(dxgiAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, ARRAYSIZE(levels),
                           D3D11_SDK_VERSION, &device, nullptr, &context);
  }
  if (FAILED(hr)) {
    error = hresultError("D3D11CreateDevice", hr);
    return nullptr;
  }
  ComPtr<ID3D11Device5> device5;
  ComPtr<ID3D11DeviceContext4> context4;
  if (FAILED(device.As(&device5)) || FAILED(context.As(&context4))) {
    error = "Direct3D 11.4 is not available (Windows 10 1703 or later is required)";
    return nullptr;
  }
  ComPtr<ID3D11Multithread> multithread;
  if (SUCCEEDED(context4.As(&multithread)))
    multithread->SetMultithreadProtected(TRUE);
  return std::make_unique<DeviceImpl>(adapter, std::move(device5), std::move(context4));
}

} // namespace shard::gpu

// Plain D3D11 device behind gpu::Device for the hook client's tests.
#pragma once

#include "gpu/windows/d3d11_device.h"

#include <wrl/client.h>

namespace shard::hook::test {

class TestDevice final : public gpu::D3D11Device {
public:
  explicit TestDevice(D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_HARDWARE)
  {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                    D3D11_SDK_VERSION, &device, nullptr, &context))) {
      device.As(&device_);
      context.As(&context_);
    }
  }
  bool valid() const { return device_ && context_; }
  const GraphicsAdapterInfo& adapter() const override { return adapter_; }
  gpu::PriorityResult gpuPriority() const override { return gpu::PriorityResult::Unknown; }
  bool lost() const override { return false; }
  ID3D11Device5* device() const override { return device_.Get(); }
  ID3D11DeviceContext4* context() const override { return context_.Get(); }

private:
  GraphicsAdapterInfo adapter_;
  Microsoft::WRL::ComPtr<ID3D11Device5> device_;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext4> context_;
};

} // namespace shard::hook::test

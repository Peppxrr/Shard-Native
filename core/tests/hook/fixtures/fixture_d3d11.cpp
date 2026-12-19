// Direct3D 11 fixture. Options: bgra8, rgb10, fp16 (default rgba8), blt
// (legacy copy-model swap chain instead of flip model), borderless.
#include "fixture.h"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace {

class D3D11Renderer final : public fixture::Renderer {
public:
  bool init(HWND window, int width, int height, const fixture::Options& options) override
  {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                 D3D11_SDK_VERSION, &device, nullptr, &context)) ||
        FAILED(device.As(&device_)) || FAILED(context.As(&context_)))
      return false;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
      return false;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.Format = options.has(L"bgra8")   ? DXGI_FORMAT_B8G8R8A8_UNORM
                  : options.has(L"rgb10") ? DXGI_FORMAT_R10G10B10A2_UNORM
                  : options.has(L"fp16")  ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                          : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = options.has(L"blt") ? DXGI_SWAP_EFFECT_DISCARD : DXGI_SWAP_EFFECT_FLIP_DISCARD;
    return SUCCEEDED(factory->CreateSwapChainForHwnd(device_.Get(), window, &desc, nullptr, nullptr, &swapChain_)) &&
           createView();
  }

  bool resize(int width, int height) override
  {
    view_.Reset();
    return SUCCEEDED(swapChain_->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                               DXGI_FORMAT_UNKNOWN, 0)) &&
           createView();
  }

  bool draw(int width, int height, int phase) override
  {
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
      const fixture::Color color = fixture::quadrantColor(quadrant, phase);
      const float value[4] = {color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, 1.0f};
      const RECT rect = fixture::quadrantRect(quadrant, width, height);
      context_->ClearView(view_.Get(), value, &rect, 1);
    }
    return SUCCEEDED(swapChain_->Present(0, 0));
  }

private:
  bool createView()
  {
    ComPtr<ID3D11Texture2D> buffer;
    return SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&buffer))) &&
           SUCCEEDED(device_->CreateRenderTargetView(buffer.Get(), nullptr, &view_));
  }

  ComPtr<ID3D11Device1> device_;
  ComPtr<ID3D11DeviceContext1> context_;
  ComPtr<IDXGISwapChain1> swapChain_;
  ComPtr<ID3D11RenderTargetView> view_;
};

} // namespace

int wmain(int argc, wchar_t** argv)
{
  D3D11Renderer renderer;
  return fixture::run(renderer, argc, argv);
}

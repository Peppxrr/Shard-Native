// Direct3D 9 fixture. Option: ex (Direct3D 9Ex device).
#include "fixture.h"

#include <d3d9.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace {

class D3D9Renderer final : public fixture::Renderer {
public:
  bool init(HWND window, int width, int height, const fixture::Options& options) override
  {
    parameters_.Windowed = TRUE;
    parameters_.SwapEffect = D3DSWAPEFFECT_DISCARD;
    parameters_.BackBufferFormat = D3DFMT_X8R8G8B8;
    parameters_.BackBufferCount = 1;
    parameters_.hDeviceWindow = window;
    parameters_.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    setSize(width, height);

    constexpr DWORD kFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING;
    if (options.has(L"ex")) {
      ComPtr<IDirect3D9Ex> d3d9;
      ComPtr<IDirect3DDevice9Ex> device;
      if (FAILED(Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d9)) ||
          FAILED(d3d9->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, kFlags, &parameters_, nullptr, &device)))
        return false;
      device_ = device;
      return true;
    }
    ComPtr<IDirect3D9> d3d9;
    d3d9.Attach(Direct3DCreate9(D3D_SDK_VERSION));
    return d3d9 &&
           SUCCEEDED(d3d9->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, kFlags, &parameters_, &device_));
  }

  bool resize(int width, int height) override
  {
    setSize(width, height);
    return SUCCEEDED(device_->Reset(&parameters_));
  }

  bool draw(int width, int height, int phase) override
  {
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
      const fixture::Color color = fixture::quadrantColor(quadrant, phase);
      const RECT rect = fixture::quadrantRect(quadrant, width, height);
      const D3DRECT target = {rect.left, rect.top, rect.right, rect.bottom};
      device_->Clear(1, &target, D3DCLEAR_TARGET, D3DCOLOR_XRGB(color.r, color.g, color.b), 1.0f, 0);
    }
    return SUCCEEDED(device_->Present(nullptr, nullptr, nullptr, nullptr));
  }

private:
  void setSize(int width, int height)
  {
    parameters_.BackBufferWidth = static_cast<UINT>(width);
    parameters_.BackBufferHeight = static_cast<UINT>(height);
  }

  D3DPRESENT_PARAMETERS parameters_ = {};
  ComPtr<IDirect3DDevice9> device_;
};

} // namespace

int wmain(int argc, wchar_t** argv)
{
  D3D9Renderer renderer;
  return fixture::run(renderer, argc, argv);
}

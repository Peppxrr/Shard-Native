// Direct3D 8 fixture, 32-bit only. The SDK no longer contains d3d8.h, so the
// four methods it needs are called through their vtable positions.
#include "fixture.h"

#include <d3d9.h>

namespace {

struct PresentParameters8 {
  UINT width, height;
  DWORD format;
  UINT backBufferCount;
  DWORD multiSampleType;
  DWORD swapEffect;
  HWND window;
  BOOL windowed;
  BOOL autoDepthStencil;
  DWORD depthStencilFormat;
  DWORD flags;
  UINT refreshRate;
  UINT presentationInterval;
};

template <typename... Args> HRESULT call(void* object, int index, Args... args)
{
  using Method = HRESULT(STDMETHODCALLTYPE*)(void*, Args...);
  return reinterpret_cast<Method>((*static_cast<void***>(object))[index])(object, args...);
}

class D3D8Renderer final : public fixture::Renderer {
public:
  bool init(HWND window, int width, int height, const fixture::Options&) override
  {
    const HMODULE module = LoadLibraryW(L"d3d8.dll");
    const auto create =
        module ? reinterpret_cast<void*(WINAPI*)(UINT)>(GetProcAddress(module, "Direct3DCreate8")) : nullptr;
    void* d3d8 = create ? create(220 /* D3D_SDK_VERSION */) : nullptr;
    if (!d3d8)
      return false;
    parameters_.width = static_cast<UINT>(width);
    parameters_.height = static_cast<UINT>(height);
    parameters_.format = D3DFMT_X8R8G8B8;
    parameters_.backBufferCount = 1;
    parameters_.swapEffect = D3DSWAPEFFECT_DISCARD;
    parameters_.window = window;
    parameters_.windowed = TRUE;
    const HRESULT hr = call<UINT, DWORD, HWND, DWORD, PresentParameters8*, void**>(
        d3d8, 15, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING, &parameters_,
        &device_);
    return SUCCEEDED(hr);
  }

  bool resize(int width, int height) override
  {
    parameters_.width = static_cast<UINT>(width);
    parameters_.height = static_cast<UINT>(height);
    return SUCCEEDED(call<PresentParameters8*>(device_, 14, &parameters_));
  }

  bool draw(int width, int height, int phase) override
  {
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
      const fixture::Color color = fixture::quadrantColor(quadrant, phase);
      const RECT rect = fixture::quadrantRect(quadrant, width, height);
      const D3DRECT target = {rect.left, rect.top, rect.right, rect.bottom};
      call<DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD>(
          device_, 36, 1, &target, D3DCLEAR_TARGET, D3DCOLOR_XRGB(color.r, color.g, color.b), 1.0f, 0);
    }
    const HRESULT hr =
        call<const RECT*, const RECT*, HWND, const RGNDATA*>(device_, 15, nullptr, nullptr, nullptr, nullptr);
    return SUCCEEDED(hr);
  }

private:
  PresentParameters8 parameters_ = {};
  void* device_ = nullptr;
};

} // namespace

int wmain(int argc, wchar_t** argv)
{
  D3D8Renderer renderer;
  return fixture::run(renderer, argc, argv);
}

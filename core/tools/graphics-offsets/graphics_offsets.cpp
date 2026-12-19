// get-graphics-offsets{32,64}.exe: measures where the Present functions of this
// Windows build live, for the detours of the graphics hook.
//
// It creates throwaway devices and prints vtable entries relative to their
// DLL. A separate process, because loading D3D8/9/10 and their drivers into the
// core would keep them there, and because the 32-bit DLLs need a 32-bit process.
//
// Ported from OBS Studio 32.2.1 plugins/win-capture/get-graphics-offsets,
// GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio contributors.
// The output format is OBS's, so either helper works with either app.
#include <windows.h>

#include <d3d10.h>
#include <d3d9.h>
#include <dxgi1_2.h>

#include <cstdint>
#include <cstdio>
#include <iterator>

namespace {

constexpr char kWindowClass[] = "get_addrs_wndclass";

uint32_t functionOffset(HMODULE module, void* object, unsigned index)
{
  const uintptr_t* vtable = *static_cast<uintptr_t**>(object);
  return static_cast<uint32_t>(vtable[index] - reinterpret_cast<uintptr_t>(module));
}

HWND createWindow()
{
  return CreateWindowExA(0, kWindowClass, "graphics offsets", WS_POPUP, 0, 0, 2, 2, nullptr, nullptr,
                         GetModuleHandleA(nullptr), nullptr);
}

// The objects are never released: the process exits right after printing, and
// drivers have crashed while tearing down such short-lived devices.

#ifndef _WIN64
// The SDK no longer ships d3d8.h. This is all that is needed of it.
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

uint32_t d3d8Present()
{
  const HWND window = createWindow();
  const HMODULE module = LoadLibraryA("d3d8.dll");
  const auto create = module ? reinterpret_cast<void*(WINAPI*)(UINT)>(GetProcAddress(module, "Direct3DCreate8")) : nullptr;
  void* d3d8 = window && create ? create(220 /* D3D_SDK_VERSION */) : nullptr;
  if (!d3d8)
    return 0;
  PresentParameters8 parameters = {};
  parameters.width = parameters.height = 2;
  parameters.format = D3DFMT_A8R8G8B8;
  parameters.backBufferCount = 1;
  parameters.swapEffect = D3DSWAPEFFECT_FLIP;
  parameters.window = window;
  parameters.windowed = TRUE;
  using CreateDevice = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, DWORD, HWND, DWORD, PresentParameters8*, void**);
  const auto createDevice = reinterpret_cast<CreateDevice>((*static_cast<void***>(d3d8))[15]);
  void* device = nullptr;
  if (FAILED(createDevice(d3d8, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, D3DCREATE_HARDWARE_VERTEXPROCESSING,
                          &parameters, &device)))
    return 0;
  return functionOffset(module, device, 15);
}
#else
uint32_t d3d8Present() { return 0; } // Direct3D 8 exists for 32-bit programs only
#endif

struct D3D9Offsets {
  uint32_t present = 0, presentEx = 0, presentSwap = 0;
  // The hook turns a plain D3D9 device into a D3D9Ex one while it shares a
  // texture by flipping a flag inside the device's private IDirect3D9 object.
  // These are the offsets of the object in the device and of the flag in it.
  uint32_t classOffset = 0, isExOffset = 0;
};

// CheckResourceResidency begins with a test of that flag:
//   mov rax, [device + classOffset]; cmp [rax + isExOffset], reg|0; jnz; ...
// `mask` selects the bits that are the same for every register choice.
struct Signature {
  uint8_t mask[22];
  uint8_t code[22];
  uint32_t classOffsetAt, isExOffsetAt;
};

#ifdef _WIN64
constexpr Signature kSignatures[] = {
    // Windows 7: mov rax,[rbx+x]; cmp [rax+y],r15d; jnz; mov r8d,imm
    {{0xF8, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0xFF, 0, 0xF8, 0xF8},
     {0x48, 0x8B, 0x80, 0, 0, 0, 0, 0x44, 0x39, 0, 0, 0, 0, 0, 0x75, 0, 0x40, 0xB8},
     3, 10},
    // Later: cmp [rax+y],ebx; jnz; mov r9d,imm
    {{0xF8, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0, 0xF8, 0xF8},
     {0x48, 0x8B, 0x80, 0, 0, 0, 0, 0x39, 0x80, 0, 0, 0, 0, 0x75, 0, 0x40, 0xB8},
     3, 9},
    // Windows 10 1803: ...; jnz; lea rdx,[message]
    {{0xF8, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0, 0xFF, 0xFF},
     {0x48, 0x8B, 0x80, 0, 0, 0, 0, 0x39, 0x80, 0, 0, 0, 0, 0x75, 0, 0x48, 0x8D},
     3, 9},
    // Windows 11 22H2: cmp dword ptr [rax+y],0; jnz; lea rdx,[message]
    {{0xF8, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xC0, 0, 0, 0, 0, 0, 0xFF, 0, 0xFF, 0xFF},
     {0x48, 0x8B, 0x80, 0, 0, 0, 0, 0x83, 0x80, 0, 0, 0, 0, 0, 0x75, 0, 0x48, 0x8D},
     3, 9},
};
#else
constexpr Signature kSignatures[] = {
    // Windows 7: mov eax,[ebx+x]; cmp [eax+y],esi; jnz; push imm
    {{0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0, 0xFF},
     {0x8B, 0x80, 0, 0, 0, 0, 0x39, 0x80, 0, 0, 0, 0, 0x75, 0, 0x68},
     2, 8},
    // Windows 10 1703: cmp dword ptr [eax+y],0; jnz; push imm
    {{0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0xFF},
     {0x8B, 0x80, 0, 0, 0, 0, 0x83, 0x80, 0, 0, 0, 0, 0x00, 0x75, 0, 0x68},
     2, 8},
    // Windows 10 1803: ...; jnz; mov edx,imm
    {{0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xFF, 0, 0xFF},
     {0x8B, 0x80, 0, 0, 0, 0, 0x83, 0x80, 0, 0, 0, 0, 0x00, 0x75, 0, 0xBA},
     2, 8},
    // Windows 11 22H2: cmp [eax+y],edi; jnz; mov edx,imm
    {{0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0xC0, 0, 0, 0, 0, 0xFF, 0, 0xFF},
     {0x8B, 0x80, 0, 0, 0, 0, 0x39, 0x80, 0, 0, 0, 0, 0x75, 0, 0xBA},
     2, 8},
};
#endif

bool matches(const uint8_t* code, const Signature& signature)
{
  for (size_t i = 0; i < std::size(signature.mask); ++i)
    if ((code[i] & signature.mask[i]) != signature.code[i])
      return false;
  return true;
}

// Only offsets that really lead to our own object and its set flag count. A
// wrong guess reads arbitrary memory, hence the exception handler.
bool leadsToFlag(const void* device, const void* d3d9, uint32_t classOffset, uint32_t isExOffset)
{
  __try {
    const auto* object = *reinterpret_cast<const uint8_t* const*>(static_cast<const uint8_t*>(device) + classOffset);
    return object == d3d9 && *reinterpret_cast<const BOOL*>(object + isExOffset) == TRUE;
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

D3D9Offsets d3d9Offsets()
{
  D3D9Offsets offsets;
  const HWND window = createWindow();
  const HMODULE module = LoadLibraryA("d3d9.dll");
  const auto create =
      module ? reinterpret_cast<HRESULT(WINAPI*)(UINT, IDirect3D9Ex**)>(GetProcAddress(module, "Direct3DCreate9Ex")) : nullptr;
  IDirect3D9Ex* d3d9 = nullptr;
  if (!window || !create || FAILED(create(D3D_SDK_VERSION, &d3d9)))
    return offsets;

  D3DPRESENT_PARAMETERS parameters = {};
  parameters.Windowed = TRUE;
  parameters.SwapEffect = D3DSWAPEFFECT_FLIP;
  parameters.BackBufferFormat = D3DFMT_A8R8G8B8;
  parameters.BackBufferWidth = parameters.BackBufferHeight = 2;
  parameters.BackBufferCount = 1;
  parameters.hDeviceWindow = window;
  parameters.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
  IDirect3DDevice9Ex* device = nullptr;
  IDirect3DSwapChain9* swapChain = nullptr;
  if (FAILED(d3d9->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                                  D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_NOWINDOWCHANGES, &parameters, nullptr,
                                  &device)) ||
      FAILED(device->GetSwapChain(0, &swapChain)))
    return offsets;

  offsets.present = functionOffset(module, device, 17);
  offsets.presentEx = functionOffset(module, device, 121);
  offsets.presentSwap = functionOffset(module, swapChain, 3);

  const uint8_t* checkResourceResidency = (*reinterpret_cast<uint8_t***>(device))[125];
  for (size_t i = 0; i < 200; ++i) {
    for (const Signature& signature : kSignatures) {
      const uint8_t* code = checkResourceResidency + i;
      if (!matches(code, signature))
        continue;
      uint32_t classOffset, isExOffset;
      memcpy(&classOffset, code + signature.classOffsetAt, sizeof(classOffset));
      memcpy(&isExOffset, code + signature.isExOffsetAt, sizeof(isExOffset));
      if (classOffset <= 0xFFFF && isExOffset <= 0xFFFF && leadsToFlag(device, d3d9, classOffset, isExOffset)) {
        offsets.classOffset = classOffset;
        offsets.isExOffset = isExOffset;
      }
      return offsets;
    }
  }
  return offsets;
}

struct DxgiOffsets {
  uint32_t present = 0, present1 = 0, resize = 0, release = 0;
};

DxgiOffsets dxgiOffsets()
{
  DxgiOffsets offsets;
  const HWND window = createWindow();
  const HMODULE module = LoadLibraryA("dxgi.dll");
  const HMODULE d3d10 = LoadLibraryA("d3d10.dll");
  if (!window || !module || !d3d10)
    return offsets;
  const auto createFactory =
      reinterpret_cast<HRESULT(WINAPI*)(REFIID, void**)>(GetProcAddress(module, "CreateDXGIFactory1"));
  const auto createDevice = reinterpret_cast<decltype(&D3D10CreateDeviceAndSwapChain)>(
      GetProcAddress(d3d10, "D3D10CreateDeviceAndSwapChain"));
  IDXGIFactory2* factory = nullptr;
  IDXGIAdapter1* adapter = nullptr;
  if (!createFactory || !createDevice || FAILED(createFactory(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&factory))) ||
      FAILED(factory->EnumAdapters1(0, &adapter)))
    return offsets;

  DXGI_SWAP_CHAIN_DESC desc = {};
  desc.BufferCount = 2;
  desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.BufferDesc.Width = desc.BufferDesc.Height = 2;
  desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  desc.OutputWindow = window;
  desc.SampleDesc.Count = 1;
  desc.Windowed = TRUE;
  IDXGISwapChain* swapChain = nullptr;
  ID3D10Device* device = nullptr;
  if (FAILED(createDevice(adapter, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0, D3D10_SDK_VERSION, &desc, &swapChain, &device)))
    return offsets;
  offsets.release = functionOffset(module, swapChain, 2);
  offsets.present = functionOffset(module, swapChain, 8);
  offsets.resize = functionOffset(module, swapChain, 13);
  IDXGISwapChain1* swapChain1 = nullptr;
  if (SUCCEEDED(swapChain->QueryInterface(__uuidof(IDXGISwapChain1), reinterpret_cast<void**>(&swapChain1))))
    offsets.present1 = functionOffset(module, swapChain1, 22);
  return offsets;
}

} // namespace

int main()
{
  SetErrorMode(SEM_FAILCRITICALERRORS);
  // The measured modules must be the system's, not a wrapper placed next to
  // this program or on the PATH.
  SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT);
  SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
  SetDllDirectoryW(L"");
  PROCESS_MITIGATION_IMAGE_LOAD_POLICY policy = {};
  policy.PreferSystem32Images = 1;
  SetProcessMitigationPolicy(ProcessImageLoadPolicy, &policy, sizeof(policy));

  WNDCLASSA windowClass = {};
  windowClass.style = CS_OWNDC;
  windowClass.hInstance = GetModuleHandleA(nullptr);
  windowClass.lpfnWndProc = DefWindowProcA;
  windowClass.lpszClassName = kWindowClass;
  if (!RegisterClassA(&windowClass))
    return 1;

  const D3D9Offsets d3d9 = d3d9Offsets();
  const uint32_t d3d8 = d3d8Present();
  const DxgiOffsets dxgi = dxgiOffsets();
  printf("[d3d8]\npresent=0x%x\n", d3d8);
  printf("[d3d9]\npresent=0x%x\npresent_ex=0x%x\npresent_swap=0x%x\nd3d9_clsoff=0x%x\nis_d3d9ex_clsoff=0x%x\n", d3d9.present,
         d3d9.presentEx, d3d9.presentSwap, d3d9.classOffset, d3d9.isExOffset);
  printf("[dxgi]\npresent=0x%x\npresent1=0x%x\nresize=0x%x\nrelease=0x%x\n", dxgi.present, dxgi.present1, dxgi.resize,
         dxgi.release);
  fflush(stdout);
  // Skips the driver DLLs' shutdown code.
  TerminateProcess(GetCurrentProcess(), 0);
}

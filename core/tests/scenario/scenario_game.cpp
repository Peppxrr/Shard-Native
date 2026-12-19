// A small "game" for the end-to-end tests: a window with a moving pattern that
// flashes white and beeps at the same moment, once per second.
//
//   shard_scenario_game.exe <title> [width height [option...]]
//   Options: focus   take the keyboard focus (only for tests that need it)
//            silent  no sound
//
// SHARD_TEST_OUTPUT=<part of a name> picks the output it plays on instead of the
// default one. The window property "SoundUnevenMs" says by how much that device
// was ahead of or behind the clock so far: virtual devices can take samples in
// bursts, and then the beeps are not where this program means them to be.
//
// The beep is far too quiet to hear. The window opens behind all others and
// never takes the focus by itself. It ends after two minutes in case the test
// that started it is gone.
#include <windows.h>

#include <audioclient.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <mmdeviceapi.h>
// After the others.
#include <functiondiscoverykeys_devpkey.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwchar>
#include <cstdint>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kResize = WM_APP + 1; // wparam, lparam: new client size
constexpr double kFlashSeconds = 0.1;
constexpr double kToneHz = 1000;
constexpr double kToneLevel = 0.004; // about -48 dB

int g_width = 0, g_height = 0;
// The client size the test asked for. Like many games the window puts itself
// back to it when something else resizes it (snap or restore features would
// otherwise make the scenarios depend on what ran before).
int g_wantedWidth = 0, g_wantedHeight = 0;
bool g_resized = false;
std::atomic<bool> g_quit{false};

double nowSeconds()
{
  static const double frequency = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(f.QuadPart);
  }();
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return static_cast<double>(t.QuadPart) / frequency;
}

bool flashing(double seconds) { return seconds - std::floor(seconds) < kFlashSeconds; }

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
  switch (message) {
  case kResize: {
    g_wantedWidth = static_cast<int>(wparam);
    g_wantedHeight = static_cast<int>(lparam);
    RECT rect = {0, 0, static_cast<LONG>(wparam), static_cast<LONG>(lparam)};
    AdjustWindowRectExForDpi(&rect, static_cast<DWORD>(GetWindowLongW(window, GWL_STYLE)), FALSE, 0, GetDpiForWindow(window));
    SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    return 0;
  }
  case WM_SIZE:
    if (wparam == SIZE_RESTORED && g_wantedWidth > 0 &&
        (LOWORD(lparam) != g_wantedWidth || HIWORD(lparam) != g_wantedHeight))
      PostMessageW(window, kResize, static_cast<WPARAM>(g_wantedWidth), g_wantedHeight);
    if (wparam != SIZE_MINIMIZED && (LOWORD(lparam) != g_width || HIWORD(lparam) != g_height)) {
      g_width = LOWORD(lparam);
      g_height = HIWORD(lparam);
      g_resized = true;
    }
    return 0;
  case WM_DESTROY: g_quit = true; return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

ComPtr<IMMDevice> outputDevice(IMMDeviceEnumerator* devices)
{
  ComPtr<IMMDevice> device;
  wchar_t wanted[200] = {};
  if (GetEnvironmentVariableW(L"SHARD_TEST_OUTPUT", wanted, ARRAYSIZE(wanted))) {
    ComPtr<IMMDeviceCollection> all;
    UINT count = 0;
    if (SUCCEEDED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all)))
      all->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
      ComPtr<IPropertyStore> properties;
      PROPVARIANT name;
      PropVariantInit(&name);
      if (SUCCEEDED(all->Item(i, &device)) && SUCCEEDED(device->OpenPropertyStore(STGM_READ, &properties)) &&
          SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR && std::wcsstr(name.pwszVal, wanted)) {
        PropVariantClear(&name);
        return device;
      }
      PropVariantClear(&name);
    }
  }
  device.Reset();
  devices->GetDefaultAudioEndpoint(eRender, eConsole, &device);
  return device;
}

// Plays the beeps so that each starts when the clock reaches a whole second.
void playBeeps(HWND window)
{
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioClock> clock;
    WAVEFORMATEX* format = nullptr;
    const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT32 size = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) ||
        !(device = outputDevice(devices.Get())) ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) || FAILED(client->GetMixFormat(&format)) ||
        format->wBitsPerSample != 32 ||
        FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 400'000, 0, format, nullptr)) ||
        FAILED(client->SetEventHandle(ready)) || FAILED(client->GetBufferSize(&size)) ||
        FAILED(client->GetService(IID_PPV_ARGS(&render))) || FAILED(client->GetService(IID_PPV_ARGS(&clock)))) {
      CoTaskMemFree(format);
      return;
    }
    const double rate = format->nSamplesPerSec;
    const UINT32 channels = format->nChannels;
    UINT64 written = 0, frequency = 1;
    clock->GetFrequency(&frequency);
    client->Start();
    double started = 0, least = 0, most = 0;
    while (!g_quit) {
      WaitForSingleObject(ready, 100);
      UINT32 queued = 0;
      BYTE* data = nullptr;
      if (FAILED(client->GetCurrentPadding(&queued)))
        break;
      const UINT32 frames = size - queued;
      // A steady device takes samples as fast as time passes.
      const double ahead = (static_cast<double>(written) - queued) / rate - nowSeconds();
      if (written > size * 10 && !started)
        started = least = most = ahead;
      if (started) {
        least = std::min(least, ahead);
        most = std::max(most, ahead);
        SetPropW(window, L"SoundUnevenMs", reinterpret_cast<HANDLE>(static_cast<INT_PTR>((most - least) * 1000)));
      }
      if (!frames || FAILED(render->GetBuffer(frames, &data)))
        continue;
      UINT64 position = 0, qpc = 0;
      clock->GetPosition(&position, &qpc);
      // When the sample `written` is played.
      const double played = static_cast<double>(position) / static_cast<double>(frequency) * rate;
      const double at = static_cast<double>(qpc) / 1e7 + (static_cast<double>(written) - played) / rate;
      auto* out = reinterpret_cast<float*>(data);
      for (UINT32 i = 0; i < frames; ++i) {
        const double t = at + i / rate;
        const double value = position && flashing(t) ? kToneLevel * std::sin(2 * std::numbers::pi * kToneHz * t) : 0;
        for (UINT32 c = 0; c < channels; ++c)
          *out++ = static_cast<float>(value);
      }
      render->ReleaseBuffer(frames, 0);
      written += frames;
    }
    client->Stop();
    CoTaskMemFree(format);
    CloseHandle(ready);
  }
  CoUninitialize();
}

class Renderer {
public:
  bool init(HWND window)
  {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
                                 &context)) ||
        FAILED(device.As(&device_)) || FAILED(context.As(&context_)) || FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
      return false;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = static_cast<UINT>(g_width);
    desc.Height = static_cast<UINT>(g_height);
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    return SUCCEEDED(factory->CreateSwapChainForHwnd(device_.Get(), window, &desc, nullptr, nullptr, &swapChain_)) && view();
  }

  bool resize()
  {
    view_.Reset();
    return SUCCEEDED(swapChain_->ResizeBuffers(0, static_cast<UINT>(g_width), static_cast<UINT>(g_height), DXGI_FORMAT_UNKNOWN, 0)) && view();
  }

  bool draw(double seconds)
  {
    const bool flash = flashing(seconds);
    const float background[4] = {flash ? 1.f : 0.05f, flash ? 1.f : 0.08f, flash ? 1.f : 0.12f, 1};
    context_->ClearRenderTargetView(view_.Get(), background);
    // A bar that crosses the window every two seconds: no two frames are alike.
    const float bar[4] = {flash ? 0.7f : 0.1f, flash ? 0.8f : 0.35f, flash ? 0.9f : 0.3f, 1};
    const double phase = seconds / 2 - std::floor(seconds / 2);
    const LONG x = static_cast<LONG>(phase * g_width);
    const RECT rect = {x, 0, std::min<LONG>(x + g_width / 10, g_width), g_height};
    context_->ClearView(view_.Get(), bar, &rect, 1);
    return SUCCEEDED(swapChain_->Present(0, 0));
  }

private:
  bool view()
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
  if (argc < 2)
    return 2;
  g_width = argc > 3 ? _wtoi(argv[2]) : 1280;
  g_height = argc > 3 ? _wtoi(argv[3]) : 720;
  const std::vector<std::wstring> options(argv + std::min(argc, 4), argv + argc);
  auto has = [&](const wchar_t* option) { return std::find(options.begin(), options.end(), option) != options.end(); };

  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  WNDCLASSW windowClass = {};
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpfnWndProc = windowProc;
  windowClass.lpszClassName = L"ShardScenarioGame";
  windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
  RegisterClassW(&windowClass);
  RECT rect = {0, 0, g_width, g_height};
  AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem());
  const HWND window = CreateWindowExW(0, windowClass.lpszClassName, argv[1], WS_OVERLAPPEDWINDOW, 60, 60, rect.right - rect.left,
                                      rect.bottom - rect.top, nullptr, nullptr, windowClass.hInstance, nullptr);
  if (!window)
    return 3;
  RECT client = {};
  GetClientRect(window, &client);
  g_wantedWidth = g_width;
  g_wantedHeight = g_height;
  g_width = client.right;
  g_height = client.bottom;
  g_resized = false;
  Renderer renderer;
  if (!renderer.init(window))
    return 77;
  if (has(L"focus"))
    ShowWindow(window, SW_SHOW);
  else
    SetWindowPos(window, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);

  std::thread sound;
  if (!has(L"silent"))
    sound = std::thread(playBeeps, window);
  // Sleep() is far too coarse in a background window.
  const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  const double end = nowSeconds() + 120;
  // "late": a game that shows its first picture only after a long start.
  const double firstPicture = nowSeconds() + (has(L"late") ? 55 : 0);
  int result = 0;
  while (!g_quit && nowSeconds() < end) {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (g_resized) {
      g_resized = false;
      if (!renderer.resize()) {
        result = 4;
        break;
      }
    }
    if (nowSeconds() >= firstPicture && !renderer.draw(nowSeconds())) {
      result = 5;
      break;
    }
    LARGE_INTEGER due;
    due.QuadPart = -60'000; // 6 ms, about 150 fps
    SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0);
    WaitForSingleObject(timer, 50);
  }
  g_quit = true;
  if (sound.joinable())
    sound.join();
  return result;
}

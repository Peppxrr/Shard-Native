// Direct3D 12 fixture. Options: rgb10, fp16 (default rgba8), borderless.
#include "fixture.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <utility>

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kBuffers = 2;

class D3D12Renderer final : public fixture::Renderer {
public:
  ~D3D12Renderer() override
  {
    if (queue_)
      waitForGpu();
    if (fenceEvent_)
      CloseHandle(fenceEvent_);
  }

  bool init(HWND window, int width, int height, const fixture::Options& options) override
  {
    ComPtr<IDXGIFactory4> factory;
    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) ||
        FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_))) ||
        FAILED(device_->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue_))))
      return false;

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.Format = options.has(L"rgb10")  ? DXGI_FORMAT_R10G10B10A2_UNORM
                  : options.has(L"fp16") ? DXGI_FORMAT_R16G16B16A16_FLOAT
                                         : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kBuffers;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> swapChain;
    if (FAILED(factory->CreateSwapChainForHwnd(queue_.Get(), window, &desc, nullptr, nullptr, &swapChain)) ||
        FAILED(swapChain.As(&swapChain_)))
      return false;

    D3D12_DESCRIPTOR_HEAP_DESC heap = {};
    heap.NumDescriptors = kBuffers;
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return fenceEvent_ && SUCCEEDED(device_->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&views_))) &&
           SUCCEEDED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator_))) &&
           SUCCEEDED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator_.Get(), nullptr,
                                                IID_PPV_ARGS(&commands_))) &&
           SUCCEEDED(commands_->Close()) &&
           SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_))) && createViews();
  }

  bool resize(int width, int height) override
  {
    waitForGpu();
    for (auto& buffer : buffers_)
      buffer.Reset();
    return SUCCEEDED(swapChain_->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                               DXGI_FORMAT_UNKNOWN, 0)) &&
           createViews();
  }

  bool draw(int width, int height, int phase) override
  {
    if (FAILED(allocator_->Reset()) || FAILED(commands_->Reset(allocator_.Get(), nullptr)))
      return false;
    const UINT index = swapChain_->GetCurrentBackBufferIndex();
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = buffers_[index].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    commands_->ResourceBarrier(1, &barrier);
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
      const fixture::Color color = fixture::quadrantColor(quadrant, phase);
      const float value[4] = {color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, 1.0f};
      const RECT rect = fixture::quadrantRect(quadrant, width, height);
      commands_->ClearRenderTargetView(view(index), value, 1, &rect);
    }
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands_->ResourceBarrier(1, &barrier);
    if (FAILED(commands_->Close()))
      return false;
    ID3D12CommandList* lists[] = {commands_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    const bool presented = SUCCEEDED(swapChain_->Present(0, 0));
    waitForGpu();
    return presented;
  }

private:
  D3D12_CPU_DESCRIPTOR_HANDLE view(UINT index) const
  {
    D3D12_CPU_DESCRIPTOR_HANDLE handle = views_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += SIZE_T{index} * device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return handle;
  }

  bool createViews()
  {
    for (UINT i = 0; i < kBuffers; ++i) {
      if (FAILED(swapChain_->GetBuffer(i, IID_PPV_ARGS(&buffers_[i]))))
        return false;
      device_->CreateRenderTargetView(buffers_[i].Get(), nullptr, view(i));
    }
    return true;
  }

  void waitForGpu()
  {
    const UINT64 value = ++fenceValue_;
    if (SUCCEEDED(queue_->Signal(fence_.Get(), value)) && fence_->GetCompletedValue() < value) {
      fence_->SetEventOnCompletion(value, fenceEvent_);
      WaitForSingleObject(fenceEvent_, 2000);
    }
  }

  ComPtr<ID3D12Device> device_;
  ComPtr<ID3D12CommandQueue> queue_;
  ComPtr<IDXGISwapChain3> swapChain_;
  ComPtr<ID3D12DescriptorHeap> views_;
  ComPtr<ID3D12Resource> buffers_[kBuffers];
  ComPtr<ID3D12CommandAllocator> allocator_;
  ComPtr<ID3D12GraphicsCommandList> commands_;
  ComPtr<ID3D12Fence> fence_;
  HANDLE fenceEvent_ = nullptr;
  UINT64 fenceValue_ = 0;
};

} // namespace

int wmain(int argc, wchar_t** argv)
{
  D3D12Renderer renderer;
  return fixture::run(renderer, argc, argv);
}

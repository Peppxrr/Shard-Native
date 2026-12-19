#include "compositor/compositor.h"

#include "compositor/draw_constants.h"
#include "gpu/windows/d3d11_device.h"
#include "log.h"

// Generated from compose.hlsl by fxc.
#include "shaders/psChroma.h"
#include "shaders/psColor.h"
#include "shaders/psCursor.h"
#include "shaders/psLuma.h"
#include "shaders/vsQuad.h"

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace shard {

namespace {

struct SurfaceViews {
  void* texture = nullptr;
  uint32_t slice = 0;
  ComPtr<ID3D11RenderTargetView> luma;
  ComPtr<ID3D11RenderTargetView> chroma;
};

struct Probe {
  ComPtr<ID3D11Texture2D> staging;
  uint64_t fence = 0; // frame that wrote it; 0 = nothing queued
};

class CompositorD3D11 final : public Compositor {
public:
  explicit CompositorD3D11(gpu::D3D11Device& device) : device_(device.device()), context_(device.context()) {}

  bool init(std::string& error)
  {
    const auto check = [&](HRESULT hr, const char* what) {
      if (SUCCEEDED(hr))
        return true;
      char text[96];
      snprintf(text, sizeof(text), "%s failed (0x%08lX)", what, static_cast<unsigned long>(hr));
      error = text;
      return false;
    };
    D3D11_BUFFER_DESC buffer{};
    buffer.ByteWidth = sizeof(DrawConstants);
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    // Monochrome cursors: see CursorOverlay::invert.
    D3D11_BLEND_DESC invert = blend;
    invert.RenderTarget[0].SrcBlend = D3D11_BLEND_INV_DEST_COLOR;

    D3D11_TEXTURE2D_DESC probe{};
    probe.Width = kProbeWidth;
    probe.Height = kProbeHeight;
    probe.MipLevels = probe.ArraySize = 1;
    probe.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    probe.SampleDesc.Count = 1;
    probe.BindFlags = D3D11_BIND_RENDER_TARGET;

    if (!check(device_->CreateVertexShader(g_vsQuad, sizeof(g_vsQuad), nullptr, &vertex_), "vertex shader") ||
        !check(device_->CreatePixelShader(g_psColor, sizeof(g_psColor), nullptr, &color_), "colour shader") ||
        !check(device_->CreatePixelShader(g_psCursor, sizeof(g_psCursor), nullptr, &cursor_), "cursor shader") ||
        !check(device_->CreatePixelShader(g_psLuma, sizeof(g_psLuma), nullptr, &luma_), "luma shader") ||
        !check(device_->CreatePixelShader(g_psChroma, sizeof(g_psChroma), nullptr, &chroma_), "chroma shader") ||
        !check(device_->CreateBuffer(&buffer, nullptr, &constants_), "constant buffer") ||
        !check(device_->CreateSamplerState(&sampler, &sampler_), "sampler") ||
        !check(device_->CreateRasterizerState(&raster, &raster_), "rasterizer state") ||
        !check(device_->CreateBlendState(&blend, &alphaBlend_), "blend state") ||
        !check(device_->CreateBlendState(&invert, &invertBlend_), "blend state") ||
        !check(device_->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "fence") ||
        !check(device_->CreateTexture2D(&probe, nullptr, &probeTarget_), "probe target") ||
        !check(device_->CreateRenderTargetView(probeTarget_.Get(), nullptr, &probeView_), "probe view"))
      return false;
    probe.Usage = D3D11_USAGE_STAGING;
    probe.BindFlags = 0;
    probe.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (auto& slot : probes_)
      if (!check(device_->CreateTexture2D(&probe, nullptr, &slot.staging), "probe staging texture"))
        return false;
    return true;
  }

  bool compose(const DrawLayer* layers, size_t count, CaptureSize canvas, CaptureSize output,
               const RenderTarget* target, bool keepCanvas) override
  {
    if (!canvas.valid() || !output.valid())
      return false;
    const SurfaceViews* surface = nullptr;
    if (target && !(surface = views(*target)))
      return false;
    bindCommonState();

    // Layers are opaque, so everything under the topmost full-canvas one is
    // invisible.
    size_t first = 0;
    for (size_t i = count; i-- > 0;) {
      if (coversCanvas(layers[i].rect, canvas)) {
        first = i;
        break;
      }
    }
    if (surface && !keepCanvas && count && first == count - 1 && coversCanvas(layers[first].rect, canvas) &&
        !layers[first].frame.cursor.texture) {
      convert(*surface, constantsFor(layers[first], canvas, output, true), layers[first].frame.texture, *target);
      return true;
    }

    if (!ensureCanvas(output))
      return false;
    const float black[4] = {0, 0, 0, 1};
    context_->ClearRenderTargetView(canvasTarget_.Get(), black);
    ID3D11RenderTargetView* canvasView = canvasTarget_.Get();
    context_->OMSetRenderTargets(1, &canvasView, nullptr);
    setViewport(output.width, output.height);
    for (size_t i = first; i < count; ++i) {
      const DrawLayer& layer = layers[i];
      draw(color_.Get(), constantsFor(layer, canvas, output, false), layer.frame.texture);
      if (layer.frame.cursor.texture)
        drawCursor(layer, canvas);
    }
    if (surface) {
      DrawConstants constants = fullCopy(output);
      convert(*surface, constants, {canvasSource_.Get()}, *target);
    }
    return true;
  }

  void submit() override
  {
    context_->Signal(fence_.Get(), ++submitted_);
    context_->Flush();
  }

  unsigned framesInFlight() override
  {
    const uint64_t done = fence_->GetCompletedValue();
    // UINT64_MAX after device removal: nothing is pending any more.
    return done >= submitted_ ? 0 : static_cast<unsigned>(submitted_ - done);
  }

  bool probeSource(int slot, const SourceFrame& frame) override
  {
    if (!frame.texture || !frame.width || !frame.height)
      return false;
    DrawLayer layer{frame, {}, {0, 0, static_cast<float>(frame.width), static_cast<float>(frame.height)}};
    DrawConstants constants =
        constantsFor(layer, {frame.width, frame.height}, {kProbeWidth, kProbeHeight}, true);
    constants.taps = 1; // sparse sampling is enough for black/frozen detection
    return probe(slot, constants, frame.texture);
  }

  bool probeCanvas(int slot) override
  {
    if (!canvasSource_)
      return false;
    DrawConstants constants = fullCopy({kProbeWidth, kProbeHeight});
    return probe(slot, constants, {canvasSource_.Get()});
  }

  bool readProbe(int slot, const ProbeReader& read) override
  {
    Probe& entry = probes_[slot];
    if (!entry.fence || fence_->GetCompletedValue() < entry.fence)
      return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    // NVIDIA's driver answers the first Map after a fence with "still drawing"
    // and only then notices that the copy is done.
    HRESULT hr = DXGI_ERROR_WAS_STILL_DRAWING;
    for (int attempt = 0; attempt < 3 && hr == DXGI_ERROR_WAS_STILL_DRAWING; ++attempt)
      hr = context_->Map(entry.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
    if (FAILED(hr))
      return false;
    read(static_cast<const uint8_t*>(mapped.pData), mapped.RowPitch);
    context_->Unmap(entry.staging.Get(), 0);
    entry.fence = 0;
    return true;
  }

private:
  void bindCommonState()
  {
    // The encoder shares this context through FFmpeg, so assume nothing.
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vertex_.Get(), nullptr, 0);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->HSSetShader(nullptr, nullptr, 0);
    context_->DSSetShader(nullptr, nullptr, 0);
    ID3D11Buffer* constants = constants_.Get();
    context_->VSSetConstantBuffers(0, 1, &constants);
    context_->PSSetConstantBuffers(0, 1, &constants);
    ID3D11SamplerState* sampler = sampler_.Get();
    context_->PSSetSamplers(0, 1, &sampler);
    context_->RSSetState(raster_.Get());
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    context_->OMSetDepthStencilState(nullptr, 0);
  }

  void setViewport(uint32_t width, uint32_t height)
  {
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    context_->RSSetViewports(1, &viewport);
  }

  void draw(ID3D11PixelShader* shader, const DrawConstants& constants, gpu::TextureView texture)
  {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      return;
    std::memcpy(mapped.pData, &constants, sizeof(constants));
    context_->Unmap(constants_.Get(), 0);
    auto* view = static_cast<ID3D11ShaderResourceView*>(texture.handle);
    context_->PSSetShader(shader, nullptr, 0);
    context_->PSSetShaderResources(0, 1, &view);
    context_->Draw(4, 0);
    // A texture left bound here would silently unbind itself, or the target,
    // when it is written next.
    view = nullptr;
    context_->PSSetShaderResources(0, 1, &view);
  }

  void drawCursor(const DrawLayer& layer, CaptureSize canvas)
  {
    const CursorOverlay& cursor = layer.frame.cursor;
    const auto constants = cursorConstants(layer, canvas);
    if (!constants)
      return;
    context_->OMSetBlendState(cursor.invert ? invertBlend_.Get() : alphaBlend_.Get(), nullptr, 0xffffffff);
    draw(cursor_.Get(), *constants, cursor.texture);
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffff);
  }

  void convert(const SurfaceViews& surface, const DrawConstants& constants, gpu::TextureView texture,
               const RenderTarget& target)
  {
    ID3D11RenderTargetView* view = surface.luma.Get();
    context_->OMSetRenderTargets(1, &view, nullptr);
    setViewport(target.width, target.height);
    draw(luma_.Get(), constants, texture);
    view = surface.chroma.Get();
    context_->OMSetRenderTargets(1, &view, nullptr);
    setViewport(target.width / 2, target.height / 2);
    draw(chroma_.Get(), constants, texture);
    view = nullptr;
    context_->OMSetRenderTargets(1, &view, nullptr);
  }

  bool probe(int slot, const DrawConstants& constants, gpu::TextureView texture)
  {
    Probe& entry = probes_[slot];
    bindCommonState();
    ID3D11RenderTargetView* view = probeView_.Get();
    context_->OMSetRenderTargets(1, &view, nullptr);
    setViewport(kProbeWidth, kProbeHeight);
    draw(color_.Get(), constants, texture);
    view = nullptr;
    context_->OMSetRenderTargets(1, &view, nullptr);
    context_->CopyResource(entry.staging.Get(), probeTarget_.Get());
    entry.fence = submitted_ + 1; // signalled by the next submit()
    return true;
  }

  bool ensureCanvas(CaptureSize size)
  {
    if (canvas_ && canvasSize_ == size)
      return true;
    canvas_.Reset();
    canvasTarget_.Reset();
    canvasSource_.Reset();
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &canvas_)) ||
        FAILED(device_->CreateRenderTargetView(canvas_.Get(), nullptr, &canvasTarget_)) ||
        FAILED(device_->CreateShaderResourceView(canvas_.Get(), nullptr, &canvasSource_))) {
      canvas_.Reset();
      logFormat("[compositor][error] canvas %ux%u could not be created", size.width, size.height);
      return false;
    }
    canvasSize_ = size;
    return true;
  }

  // Encoder surfaces are a small fixed pool; their views live until the pool
  // changes.
  const SurfaceViews* views(const RenderTarget& target)
  {
    for (const auto& entry : surfaces_)
      if (entry.texture == target.texture && entry.slice == target.slice)
        return &entry;
    auto* texture = static_cast<ID3D11Texture2D*>(target.texture);
    D3D11_TEXTURE2D_DESC texDesc{};
    texture->GetDesc(&texDesc);
    D3D11_RENDER_TARGET_VIEW_DESC desc{};
    desc.Format = DXGI_FORMAT_R8_UNORM;
    if (texDesc.ArraySize > 1) {
      desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
      desc.Texture2DArray.FirstArraySlice = target.slice;
      desc.Texture2DArray.ArraySize = 1;
    } else {
      desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    }
    SurfaceViews entry;
    entry.texture = target.texture;
    entry.slice = target.slice;
    HRESULT hr = device_->CreateRenderTargetView(texture, &desc, &entry.luma);
    desc.Format = DXGI_FORMAT_R8G8_UNORM;
    if (SUCCEEDED(hr))
      hr = device_->CreateRenderTargetView(texture, &desc, &entry.chroma);
    if (FAILED(hr)) {
      logFormat("[compositor][error] NV12 render target view failed (0x%08lX)", static_cast<unsigned long>(hr));
      return nullptr;
    }
    // A view keeps its texture alive, so drop the views of the previous pool.
    constexpr size_t kMaxSurfaces = 32;
    if (surfaces_.size() >= kMaxSurfaces)
      surfaces_.clear();
    surfaces_.push_back(std::move(entry));
    return &surfaces_.back();
  }

public:
  void forgetTargets() override { surfaces_.clear(); }

private:
  ID3D11Device5* device_;
  ID3D11DeviceContext4* context_;
  ComPtr<ID3D11VertexShader> vertex_;
  ComPtr<ID3D11PixelShader> color_, cursor_, luma_, chroma_;
  ComPtr<ID3D11Buffer> constants_;
  ComPtr<ID3D11SamplerState> sampler_;
  ComPtr<ID3D11RasterizerState> raster_;
  ComPtr<ID3D11BlendState> alphaBlend_, invertBlend_;
  ComPtr<ID3D11Fence> fence_;
  uint64_t submitted_ = 0;

  CaptureSize canvasSize_;
  ComPtr<ID3D11Texture2D> canvas_;
  ComPtr<ID3D11RenderTargetView> canvasTarget_;
  ComPtr<ID3D11ShaderResourceView> canvasSource_;

  ComPtr<ID3D11Texture2D> probeTarget_;
  ComPtr<ID3D11RenderTargetView> probeView_;
  Probe probes_[kProbeSlots];

  std::vector<SurfaceViews> surfaces_;
};

} // namespace

std::unique_ptr<Compositor> Compositor::create(gpu::Device& device, std::string& error)
{
  auto compositor = std::make_unique<CompositorD3D11>(gpu::d3d11(device));
  if (!compositor->init(error))
    return nullptr;
  return compositor;
}

} // namespace shard

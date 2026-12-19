#include "render/windows/d3d11_backend.h"

#include <RmlUi/Core/Vertex.h>

#include <algorithm>
#include <cstring>
#include <iterator>

#include <PS_BlendMask.h>
#include <PS_Blur.h>
#include <PS_Colour.h>
#include <PS_ColourMatrix.h>
#include <PS_Copy.h>
#include <PS_Gradient.h>
#include <PS_Halve.h>
#include <PS_MaskDraw.h>
#include <PS_MaskIntersect.h>
#include <PS_Replace.h>
#include <PS_Scale.h>
#include <PS_Shadow.h>
#include <PS_Texture.h>
#include <PS_VideoRgb.h>
#include <PS_VideoYuv.h>
#include <VS_Blit.h>
#include <VS_Main.h>

namespace shard::ui {

namespace {

constexpr DXGI_FORMAT kColour = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr UINT kClipSlot = 3;

struct Code {
  const void* data;
  size_t size;
};
#define CODE(name) {k##name, sizeof k##name}
// In the order of GpuBackend::Program.
constexpr Code kPixelShaders[] = {
    CODE(PS_Colour),   CODE(PS_Texture),  CODE(PS_MaskDraw), CODE(PS_MaskIntersect), CODE(PS_Gradient),
    CODE(PS_VideoYuv), CODE(PS_VideoRgb), CODE(PS_Copy),     CODE(PS_Replace),       CODE(PS_ColourMatrix),
    CODE(PS_BlendMask), CODE(PS_Shadow),  CODE(PS_Halve),    CODE(PS_Blur),          CODE(PS_Scale),
};
#undef CODE

D3D11_BOX boxOf(const Rml::Rectanglei& r)
{
  return CD3D11_BOX(r.Left(), r.Top(), 0, r.Right(), r.Bottom(), 1);
}

D3D11_RECT rectOf(const Rml::Rectanglei& r) { return {r.Left(), r.Top(), r.Right(), r.Bottom()}; }

} // namespace

struct D3D11Backend::Pipeline {
  ComPtr<ID3D11VertexShader> mesh, rectangle;
  ComPtr<ID3D11PixelShader> pixel[static_cast<size_t>(Program::Count)];
  ComPtr<ID3D11InputLayout> layout;
  ComPtr<ID3D11Buffer> blocks[static_cast<size_t>(Block::Count)];
  ComPtr<ID3D11SamplerState> samplers[3]; // wrap, border, clamp
  ComPtr<ID3D11RasterizerState> raster;
  ComPtr<ID3D11DepthStencilState> noDepth;
  ComPtr<ID3D11BlendState> blend[static_cast<size_t>(Blend::Count)];
};

// Views of a decoder's surface, which is used again and again.
struct D3D11Backend::VideoSlot {
  ComPtr<ID3D11Texture2D> texture;
  uint32_t slice = 0;
  Surface planes[2];
  uint64_t lastUsed = 0;
};

D3D11Backend::D3D11Backend() = default;

D3D11Backend::~D3D11Backend()
{
  detach();
}

bool D3D11Backend::attach(ID3D11Device* device, std::string& error)
{
  static_assert(std::size(kPixelShaders) == static_cast<size_t>(Program::Count));
  detach();
  device_ = device;
  ComPtr<ID3D11DeviceContext> context;
  device->GetImmediateContext(&context);
  if (FAILED(context.As(&context_))) {
    error = "Direct3D 11.1 is not available";
    device_.Reset();
    return false;
  }

  auto p = std::make_unique<Pipeline>();
  HRESULT hr = S_OK;
  auto check = [&](HRESULT result) {
    if (SUCCEEDED(hr))
      hr = result;
  };
  check(device->CreateVertexShader(kVS_Main, sizeof kVS_Main, nullptr, &p->mesh));
  check(device->CreateVertexShader(kVS_Blit, sizeof kVS_Blit, nullptr, &p->rectangle));
  for (size_t i = 0; i < std::size(kPixelShaders); ++i)
    check(device->CreatePixelShader(kPixelShaders[i].data, kPixelShaders[i].size, nullptr, &p->pixel[i]));

  const D3D11_INPUT_ELEMENT_DESC elements[] = {
      {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Rml::Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(Rml::Vertex, colour), D3D11_INPUT_PER_VERTEX_DATA, 0},
      {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Rml::Vertex, tex_coord), D3D11_INPUT_PER_VERTEX_DATA, 0},
  };
  check(device->CreateInputLayout(elements, 3, kVS_Main, sizeof kVS_Main, &p->layout));

  const size_t sizes[] = {sizeof(DrawConstants), std::max(sizeof(GradientConstants), sizeof(VideoConstants)), sizeof(BlitConstants)};
  for (size_t i = 0; i < std::size(sizes); ++i) {
    const CD3D11_BUFFER_DESC desc(static_cast<UINT>((sizes[i] + 15) / 16 * 16), D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC,
                                  D3D11_CPU_ACCESS_WRITE);
    check(device->CreateBuffer(&desc, nullptr, &p->blocks[i]));
  }

  const D3D11_TEXTURE_ADDRESS_MODE modes[] = {D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_CLAMP};
  for (size_t i = 0; i < std::size(modes); ++i) {
    CD3D11_SAMPLER_DESC desc(D3D11_DEFAULT);
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.AddressU = desc.AddressV = desc.AddressW = modes[i];
    std::fill(std::begin(desc.BorderColor), std::end(desc.BorderColor), 0.f);
    check(device->CreateSamplerState(&desc, &p->samplers[i]));
  }

  CD3D11_RASTERIZER_DESC raster(D3D11_DEFAULT);
  raster.CullMode = D3D11_CULL_NONE;
  raster.ScissorEnable = TRUE;
  raster.DepthClipEnable = FALSE;
  check(device->CreateRasterizerState(&raster, &p->raster));
  CD3D11_DEPTH_STENCIL_DESC depth(D3D11_DEFAULT);
  depth.DepthEnable = FALSE;
  check(device->CreateDepthStencilState(&depth, &p->noDepth));

  auto blend = [&](Blend mode, bool enable, D3D11_BLEND_OP op, D3D11_BLEND src, D3D11_BLEND dst, D3D11_BLEND dstAlpha) {
    CD3D11_BLEND_DESC desc(D3D11_DEFAULT);
    auto& target = desc.RenderTarget[0];
    target.BlendEnable = enable;
    target.SrcBlend = target.SrcBlendAlpha = src;
    target.DestBlend = dst;
    target.DestBlendAlpha = dstAlpha;
    target.BlendOp = target.BlendOpAlpha = op;
    check(device->CreateBlendState(&desc, &p->blend[static_cast<size_t>(mode)]));
  };
  const auto add = D3D11_BLEND_OP_ADD;
  blend(Blend::Over, true, add, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA);
  blend(Blend::Replace, false, add, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ZERO);
  blend(Blend::KeepUnderMask, true, add, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_INV_SRC1_ALPHA);
  blend(Blend::Max, true, D3D11_BLEND_OP_MAX, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE);
  blend(Blend::Subtract, true, add, D3D11_BLEND_ZERO, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA);

  if (FAILED(hr)) {
    error = "Direct3D 11 setup failed";
    context_.Reset();
    device_.Reset();
    return false;
  }
  pipeline_ = std::move(p);
  return true;
}

void D3D11Backend::detach()
{
  releaseAll();
  videoSlots_.clear();
  frame_ = {};
  pipeline_.reset();
  if (context_) {
    context_->ClearState();
    context_->Flush();
  }
  context_.Reset();
  device_.Reset();
}

// --- resources ---------------------------------------------------------------

GpuBackend::ImagePtr D3D11Backend::createTarget(int width, int height, bool coverage)
{
  auto target = std::make_unique<Surface>();
  const CD3D11_TEXTURE2D_DESC desc(coverage ? DXGI_FORMAT_R8_UNORM : kColour, static_cast<UINT>(width), static_cast<UINT>(height), 1, 1,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
  if (SUCCEEDED(device_->CreateTexture2D(&desc, nullptr, &target->texture))) {
    device_->CreateRenderTargetView(target->texture.Get(), nullptr, &target->rtv);
    device_->CreateShaderResourceView(target->texture.Get(), nullptr, &target->srv);
    clear(*target, Rml::Vector4f(0.f));
  }
  return target;
}

GpuBackend::ImagePtr D3D11Backend::createPicture(int width, int height, const void* rgba, bool mipmaps)
{
  CD3D11_TEXTURE2D_DESC desc(kColour, static_cast<UINT>(width), static_cast<UINT>(height), 1, mipmaps ? 0u : 1u);
  if (mipmaps) {
    desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
  } else if (rgba) {
    desc.Usage = D3D11_USAGE_IMMUTABLE;
  }
  const D3D11_SUBRESOURCE_DATA data = {rgba, static_cast<UINT>(width) * 4, 0};
  auto picture = std::make_unique<Surface>();
  if (FAILED(device_->CreateTexture2D(&desc, mipmaps || !rgba ? nullptr : &data, &picture->texture)) ||
      FAILED(device_->CreateShaderResourceView(picture->texture.Get(), nullptr, &picture->srv)))
    return nullptr;
  if (mipmaps) {
    context_->UpdateSubresource(picture->texture.Get(), 0, nullptr, rgba, data.SysMemPitch, 0);
    context_->GenerateMips(picture->srv.Get());
  }
  return picture;
}

// Decoders hand out slices of one texture array, so every video plane is seen
// as an array.
GpuBackend::ImagePtr D3D11Backend::createPlane(Format format, int width, int height)
{
  constexpr DXGI_FORMAT formats[] = {kColour,           DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8_UNORM,
                                     DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R16_UNORM,      DXGI_FORMAT_R16G16_UNORM};
  const DXGI_FORMAT dxgi = formats[static_cast<size_t>(format)];
  const CD3D11_TEXTURE2D_DESC desc(dxgi, static_cast<UINT>(width), static_cast<UINT>(height), 1, 1, D3D11_BIND_SHADER_RESOURCE,
                                   D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
  const CD3D11_SHADER_RESOURCE_VIEW_DESC view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, dxgi, 0, 1, 0, 1);
  auto plane = std::make_unique<Surface>();
  if (FAILED(device_->CreateTexture2D(&desc, nullptr, &plane->texture)) ||
      FAILED(device_->CreateShaderResourceView(plane->texture.Get(), &view, &plane->srv)))
    return nullptr;
  return plane;
}

void D3D11Backend::updatePlane(Image& plane, Format format, int width, int height, const uint8_t* data, int stride)
{
  constexpr size_t pixel[] = {4, 4, 1, 2, 2, 4};
  ID3D11Texture2D* texture = static_cast<Surface&>(plane).texture.Get();
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (FAILED(context_->Map(texture, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
    return;
  const size_t bytes = static_cast<size_t>(width) * pixel[static_cast<size_t>(format)];
  for (int y = 0; y < height; ++y)
    std::memcpy(static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(mapped.RowPitch) * static_cast<size_t>(y),
                data + static_cast<ptrdiff_t>(stride) * y, bytes);
  context_->Unmap(texture, 0);
}

std::unique_ptr<GpuBackend::Buffer> D3D11Backend::createBuffer(uint32_t bytes)
{
  auto out = std::make_unique<VertexBuffer>();
  const CD3D11_BUFFER_DESC desc(bytes, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER);
  return SUCCEEDED(device_->CreateBuffer(&desc, nullptr, &out->buffer)) ? std::move(out) : nullptr;
}

void D3D11Backend::write(Buffer& buffer, uint32_t offset, const void* data, uint32_t bytes)
{
  const CD3D11_BOX box(static_cast<LONG>(offset), 0, 0, static_cast<LONG>(offset + bytes), 1, 1);
  context_->UpdateSubresource(static_cast<VertexBuffer&>(buffer).buffer.Get(), 0, &box, data, 0, 0);
}

void D3D11Backend::clear(Image& target, Rml::Vector4f value)
{
  const float colour[4] = {value.x, value.y, value.z, value.w};
  if (ID3D11RenderTargetView* view = static_cast<Surface&>(target).rtv.Get())
    context_->ClearRenderTargetView(view, colour);
}

void D3D11Backend::clear(Image& target, const Rect& part)
{
  const float zero[4] = {};
  const D3D11_RECT r = rectOf(part);
  if (ID3D11RenderTargetView* view = static_cast<Surface&>(target).rtv.Get())
    context_->ClearView(view, zero, &r, 1);
}

void D3D11Backend::copy(Image& to, Rml::Vector2i at, Image& from, const Rect& part)
{
  const D3D11_BOX box = boxOf(part);
  ID3D11Texture2D *source = static_cast<Surface&>(from).texture.Get(), *target = static_cast<Surface&>(to).texture.Get();
  if (source && target)
    context_->CopySubresourceRegion(target, 0, static_cast<UINT>(at.x), static_cast<UINT>(at.y), 0, source, 0, &box);
}

void D3D11Backend::constants(Block block, const void* data, size_t bytes)
{
  ID3D11Buffer* buffer = pipeline_->blocks[static_cast<size_t>(block)].Get();
  D3D11_MAPPED_SUBRESOURCE mapped;
  if (SUCCEEDED(context_->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
    std::memcpy(mapped.pData, data, bytes);
    context_->Unmap(buffer, 0);
  }
}

// --- frames ------------------------------------------------------------------

void D3D11Backend::beginFrame(ID3D11Texture2D* target, int width, int height, Rml::Colourb background)
{
  frame_ = {};
  frame_.texture = target;
  device_->CreateRenderTargetView(target, nullptr, &frame_.rtv);
  device_->CreateShaderResourceView(target, nullptr, &frame_.srv);
  startFrame(frame_, width, height, background);

  const CD3D11_VIEWPORT viewport(0.f, 0.f, static_cast<float>(width), static_cast<float>(height));
  context_->RSSetViewports(1, &viewport);
  context_->RSSetState(pipeline_->raster.Get());
  context_->OMSetDepthStencilState(pipeline_->noDepth.Get(), 0);
  context_->PSSetSamplers(0, 3, pipeline_->samplers[0].GetAddressOf());
  context_->VSSetConstantBuffers(0, 3, pipeline_->blocks[0].GetAddressOf());
  context_->PSSetConstantBuffers(0, 3, pipeline_->blocks[0].GetAddressOf());
  // Decoders use the context between frames.
  unbindImages();
  target_ = nullptr;
  program_ = Program::Count;
  blend_ = Blend::Count;
  vertices_ = nullptr;
  context_->IASetInputLayout(nullptr);
  context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  context_->VSSetShader(pipeline_->rectangle.Get(), nullptr, 0);
  scissor_ = Rect::FromSize({-1, -1});
}

void D3D11Backend::endFrame()
{
  unbindImages();
  context_->OMSetRenderTargets(0, nullptr, nullptr);
  target_ = nullptr;
  // A swap chain cannot be resized while anything refers to its buffer.
  frame_ = {};
}

void D3D11Backend::trimTargets()
{
  GpuBackend::trimTargets();
  std::erase_if(videoSlots_, [this](const auto& slot) { return slot->lastUsed + 1 < frameNumber_; });
}

void D3D11Backend::bindImage(UINT slot, ID3D11ShaderResourceView* view)
{
  if (images_[slot] == view)
    return;
  images_[slot] = view;
  context_->PSSetShaderResources(slot, 1, &view);
}

void D3D11Backend::unbindImages()
{
  std::fill(std::begin(images_), std::end(images_), nullptr);
  context_->PSSetShaderResources(0, 4, images_);
}

void D3D11Backend::apply(const State& state, bool mesh)
{
  if (ID3D11RenderTargetView* target = static_cast<Surface*>(state.target)->rtv.Get(); target != target_) {
    // It may still be bound for reading, from an earlier pass.
    unbindImages();
    context_->OMSetRenderTargets(1, &target, nullptr);
    target_ = target;
  }
  for (UINT i = 0; i < 2; ++i)
    if (state.images[i])
      bindImage(i, static_cast<Surface*>(state.images[i])->srv.Get());
  if (state.clip)
    bindImage(kClipSlot, static_cast<Surface*>(state.clip)->srv.Get());
  if (state.scissor != scissor_) {
    scissor_ = state.scissor;
    const D3D11_RECT r = rectOf(scissor_);
    context_->RSSetScissorRects(1, &r);
  }
  if (state.blend != blend_) {
    blend_ = state.blend;
    context_->OMSetBlendState(pipeline_->blend[static_cast<size_t>(blend_)].Get(), nullptr, 0xffffffff);
  }
  if (state.program != program_) {
    program_ = state.program;
    context_->PSSetShader(pipeline_->pixel[static_cast<size_t>(program_)].Get(), nullptr, 0);
  }
  if (mesh != (vertices_ != nullptr)) {
    context_->IASetInputLayout(mesh ? pipeline_->layout.Get() : nullptr);
    context_->IASetPrimitiveTopology(mesh ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(mesh ? pipeline_->mesh.Get() : pipeline_->rectangle.Get(), nullptr, 0);
  }
}

void D3D11Backend::drawMesh(const State& state, const Mesh& mesh)
{
  apply(state, true);
  if (vertices_ != mesh.buffer || wide_ != mesh.wide) {
    vertices_ = mesh.buffer;
    wide_ = mesh.wide;
    const UINT stride = sizeof(Rml::Vertex), offset = 0;
    ID3D11Buffer* buffer = static_cast<VertexBuffer*>(mesh.buffer)->buffer.Get();
    context_->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
    context_->IASetIndexBuffer(buffer, wide_ ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT, 0);
  }
  context_->DrawIndexed(mesh.indexCount, mesh.indexOffset / (wide_ ? 4 : 2), static_cast<INT>(mesh.firstVertex));
  if (state.program == Program::VideoYuv || state.program == Program::VideoRgb) {
    // Let the decoder write to the surface again.
    bindImage(0, nullptr);
    bindImage(1, nullptr);
  }
}

void D3D11Backend::drawRect(const State& state)
{
  apply(state, false);
  vertices_ = nullptr;
  context_->Draw(4, 0);
}

// --- video -------------------------------------------------------------------

void D3D11Backend::forgetVideo()
{
  videoSlots_.clear();
}

bool D3D11Backend::importVideo(const media::VideoFrame& frame, uint64_t version, VideoPlanes& keep, Image* (&images)[2],
                               Rml::Vector2f& size)
{
  auto* texture = static_cast<ID3D11Texture2D*>(frame.texture);
  if (!texture)
    return false;
  D3D11_TEXTURE2D_DESC desc;
  texture->GetDesc(&desc);
  uint32_t slice = frame.arraySlice;
  if (!(desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)) {
    // Some drivers refuse decoder surfaces that can also be sampled.
    const int width = static_cast<int>(desc.Width), height = static_cast<int>(desc.Height);
    if (!keep.images[0] || keep.width != width || keep.height != height || keep.format != frame.format) {
      auto copy = std::make_unique<Surface>();
      const CD3D11_TEXTURE2D_DESC plain(desc.Format, desc.Width, desc.Height, 1, 1);
      if (FAILED(device_->CreateTexture2D(&plain, nullptr, &copy->texture)))
        return false;
      keep = {};
      keep.images[0] = std::move(copy);
      keep.width = width;
      keep.height = height;
      keep.format = frame.format;
    }
    ID3D11Texture2D* copy = static_cast<Surface&>(*keep.images[0]).texture.Get();
    if (keep.version != version)
      context_->CopySubresourceRegion(copy, 0, 0, 0, 0, texture, slice, nullptr);
    keep.version = version;
    texture = copy;
    slice = 0;
  }
  auto slot = std::find_if(videoSlots_.begin(), videoSlots_.end(),
                           [&](const auto& s) { return s->texture.Get() == texture && s->slice == slice; });
  if (slot == videoSlots_.end()) {
    if (videoSlots_.size() >= 48)
      videoSlots_.erase(std::min_element(videoSlots_.begin(), videoSlots_.end(),
                                         [](const auto& a, const auto& b) { return a->lastUsed < b->lastUsed; }));
    auto fresh = std::make_unique<VideoSlot>();
    fresh->texture = texture;
    fresh->slice = slice;
    const bool deep = frame.format == media::FrameFormat::P010, yuv = frame.format != media::FrameFormat::Bgra;
    const DXGI_FORMAT formats[2] = {!yuv ? desc.Format : deep ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM,
                                    deep ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM};
    for (size_t i = 0; i < (yuv ? 2u : 1u); ++i) {
      const CD3D11_SHADER_RESOURCE_VIEW_DESC view(D3D11_SRV_DIMENSION_TEXTURE2DARRAY, formats[i], 0, 1, slice, 1);
      if (FAILED(device_->CreateShaderResourceView(texture, &view, &fresh->planes[i].srv)))
        return false;
    }
    videoSlots_.push_back(std::move(fresh));
    slot = videoSlots_.end() - 1;
  }
  (*slot)->lastUsed = frameNumber_;
  images[0] = &(*slot)->planes[0];
  images[1] = &(*slot)->planes[1];
  size = {static_cast<float>(desc.Width), static_cast<float>(desc.Height)};
  return true;
}

} // namespace shard::ui

#include "render/recorder.h"

#include <cstring>

namespace shard::ui {

namespace {
uint64_t bits(float value)
{
  uint32_t raw = 0;
  std::memcpy(&raw, &value, sizeof raw);
  return raw;
}
} // namespace

FrameRecorder::~FrameRecorder()
{
  end(false);
}

void FrameRecorder::mix(uint64_t value)
{
  // Multiply and fold (wyhash style): cheap and order dependent.
  hash_ ^= value + 0x9e3779b97f4a7c15ull;
  hash_ *= 0xff51afd7ed558ccdull;
  hash_ ^= hash_ >> 32;
}

FrameRecorder::Command& FrameRecorder::push(Op op)
{
  mix(static_cast<uint64_t>(op) + 1);
  commands_.push_back({op});
  return commands_.back();
}

FrameRecorder::Resource* FrameRecorder::wrap(uintptr_t handle)
{
  return handle ? new Resource{handle, ++serial_} : nullptr;
}

void FrameRecorder::begin(History& window)
{
  end(false);
  window_ = &window;
  hash_ = 0x2545f4914f6cdd1dull;
  depth_ = 0;
  savedMasks_ = 0;
  mustReplay_ = false;
}

bool FrameRecorder::changed() const
{
  return mustReplay_ || !window_ || !window_->valid || hash_ != window_->hash;
}

void FrameRecorder::end(bool replayed)
{
  if (window_) {
    if (replayed)
      *window_ = {hash_, 0, true};
    window_->count = static_cast<uint32_t>(commands_.size());
  }
  window_ = nullptr;
  commands_.clear();
  transforms_.clear();
  filters_.clear();
  auto released = std::move(released_);
  released_.clear();
  for (auto& [kind, resource] : released)
    destroy(kind, resource);
}

void FrameRecorder::replay()
{
  layers_.assign(1, 0);
  for (const Command& c : commands_) {
    switch (c.op) {
    case Op::Geometry:
      backend_.RenderGeometry(c.geometry->handle, c.translation, c.texture ? c.texture->handle : 0);
      break;
    case Op::Shader:
      backend_.RenderShader(c.extra->handle, c.geometry->handle, c.translation, c.texture ? c.texture->handle : 0);
      break;
    case Op::ScissorOff: backend_.EnableScissorRegion(false); break;
    case Op::Scissor:
      backend_.EnableScissorRegion(true);
      backend_.SetScissorRegion(Rml::Rectanglei::FromCorners({c.rect[0], c.rect[1]}, {c.rect[2], c.rect[3]}));
      break;
    case Op::ClipMask: backend_.EnableClipMask(c.flag != 0); break;
    case Op::RenderClipMask:
      backend_.RenderToClipMask(static_cast<Rml::ClipMaskOperation>(c.flag), c.geometry->handle, c.translation);
      break;
    case Op::Transform: backend_.SetTransform(c.flag ? &transforms_[c.index] : nullptr); break;
    case Op::PushLayer: layers_.push_back(backend_.PushLayer()); break;
    case Op::PopLayer:
      backend_.PopLayer();
      layers_.pop_back();
      break;
    case Op::Composite: {
      std::vector<Rml::CompiledFilterHandle> handles;
      handles.reserve(c.count);
      for (uint32_t i = 0; i < c.count; ++i)
        if (const uintptr_t handle = filters_[c.index + i]->handle)
          handles.push_back(handle);
      backend_.CompositeLayers(layers_[static_cast<size_t>(c.rect[0])], layers_[static_cast<size_t>(c.rect[1])],
                               static_cast<Rml::BlendMode>(c.flag), handles);
      break;
    }
    case Op::SaveTexture: c.extra->handle = backend_.SaveLayerAsTexture(); break;
    case Op::SaveMask: c.extra->handle = backend_.SaveLayerAsMaskImage(); break;
    }
  }
}

void FrameRecorder::destroy(Kind kind, Resource* resource)
{
  if (resource->handle) {
    switch (kind) {
    case Kind::Geometry: backend_.ReleaseGeometry(resource->handle); break;
    case Kind::Texture: backend_.ReleaseTexture(resource->handle); break;
    case Kind::Filter: backend_.ReleaseFilter(resource->handle); break;
    case Kind::Shader: backend_.ReleaseShader(resource->handle); break;
    }
  }
  delete resource;
}

void FrameRecorder::release(Kind kind, uintptr_t handle)
{
  auto* resource = reinterpret_cast<Resource*>(handle);
  if (!resource)
    return;
  // Recorded commands may still refer to it.
  if (window_)
    released_.emplace_back(kind, resource);
  else
    destroy(kind, resource);
}

Rml::CompiledGeometryHandle FrameRecorder::CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices)
{
  return reinterpret_cast<uintptr_t>(wrap(backend_.CompileGeometry(vertices, indices)));
}

void FrameRecorder::ReleaseGeometry(Rml::CompiledGeometryHandle geometry)
{
  if (window_ && geometry)
    backend_.keepVertices(reinterpret_cast<const Resource*>(geometry)->handle);
  release(Kind::Geometry, geometry);
}

void FrameRecorder::RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation, Rml::TextureHandle texture)
{
  Command& c = push(Op::Geometry);
  c.geometry = reinterpret_cast<const Resource*>(geometry);
  c.texture = reinterpret_cast<const Resource*>(texture);
  c.translation = translation;
  mix(c.geometry->serial);
  mix(c.texture ? c.texture->serial : 0);
  mix(bits(translation.x) << 32 | bits(translation.y));
}

Rml::TextureHandle FrameRecorder::LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source)
{
  return reinterpret_cast<uintptr_t>(wrap(backend_.LoadTexture(dimensions, source)));
}

Rml::TextureHandle FrameRecorder::GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions)
{
  return reinterpret_cast<uintptr_t>(wrap(backend_.GenerateTexture(source, dimensions)));
}

void FrameRecorder::ReleaseTexture(Rml::TextureHandle texture)
{
  release(Kind::Texture, texture);
}

void FrameRecorder::EnableScissorRegion(bool enable)
{
  // RmlUi always follows an enable with SetScissorRegion.
  if (!enable)
    push(Op::ScissorOff);
}

void FrameRecorder::SetScissorRegion(Rml::Rectanglei region)
{
  Command& c = push(Op::Scissor);
  c.rect[0] = region.Left();
  c.rect[1] = region.Top();
  c.rect[2] = region.Right();
  c.rect[3] = region.Bottom();
  mix(static_cast<uint64_t>(static_cast<uint32_t>(c.rect[0])) << 32 | static_cast<uint32_t>(c.rect[1]));
  mix(static_cast<uint64_t>(static_cast<uint32_t>(c.rect[2])) << 32 | static_cast<uint32_t>(c.rect[3]));
}

void FrameRecorder::EnableClipMask(bool enable)
{
  push(Op::ClipMask).flag = enable;
  mix(enable);
}

void FrameRecorder::RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation)
{
  Command& c = push(Op::RenderClipMask);
  c.flag = static_cast<uint8_t>(operation);
  c.geometry = reinterpret_cast<const Resource*>(geometry);
  c.translation = translation;
  mix(c.flag);
  mix(c.geometry->serial);
  mix(bits(translation.x) << 32 | bits(translation.y));
}

void FrameRecorder::SetTransform(const Rml::Matrix4f* transform)
{
  Command& c = push(Op::Transform);
  c.flag = transform != nullptr;
  if (transform) {
    c.index = static_cast<uint32_t>(transforms_.size());
    transforms_.push_back(*transform);
    for (int i = 0; i < 16; i += 2)
      mix(bits(transform->data()[i]) << 32 | bits(transform->data()[i + 1]));
  }
}

Rml::LayerHandle FrameRecorder::PushLayer()
{
  push(Op::PushLayer);
  return ++depth_;
}

void FrameRecorder::PopLayer()
{
  push(Op::PopLayer);
  --depth_;
}

void FrameRecorder::CompositeLayers(Rml::LayerHandle source, Rml::LayerHandle destination, Rml::BlendMode blend,
                                    Rml::Span<const Rml::CompiledFilterHandle> filters)
{
  Command& c = push(Op::Composite);
  c.flag = static_cast<uint8_t>(blend);
  c.rect[0] = static_cast<int>(source);
  c.rect[1] = static_cast<int>(destination);
  c.index = static_cast<uint32_t>(filters_.size());
  c.count = static_cast<uint32_t>(filters.size());
  mix(static_cast<uint64_t>(source) << 32 | static_cast<uint32_t>(destination));
  mix(c.flag);
  for (const Rml::CompiledFilterHandle filter : filters) {
    filters_.push_back(reinterpret_cast<const Resource*>(filter));
    mix(filters_.back()->serial);
  }
}

Rml::TextureHandle FrameRecorder::SaveLayerAsTexture()
{
  Command& c = push(Op::SaveTexture);
  c.extra = new Resource{0, ++serial_};
  // Later frames use this texture, so it has to exist even if nothing else on
  // the page changed.
  mustReplay_ = true;
  return reinterpret_cast<uintptr_t>(c.extra);
}

Rml::CompiledFilterHandle FrameRecorder::SaveLayerAsMaskImage()
{
  // RmlUi saves mask images again in every frame. Their position in the frame
  // identifies them; their content is already part of the hash.
  Command& c = push(Op::SaveMask);
  c.extra = new Resource{0, ++savedMasks_ | (1ull << 63)};
  return reinterpret_cast<uintptr_t>(c.extra);
}

Rml::CompiledFilterHandle FrameRecorder::CompileFilter(const Rml::String& name, const Rml::Dictionary& parameters)
{
  return reinterpret_cast<uintptr_t>(wrap(backend_.CompileFilter(name, parameters)));
}

void FrameRecorder::ReleaseFilter(Rml::CompiledFilterHandle filter)
{
  release(Kind::Filter, filter);
}

Rml::CompiledShaderHandle FrameRecorder::CompileShader(const Rml::String& name, const Rml::Dictionary& parameters)
{
  return reinterpret_cast<uintptr_t>(wrap(backend_.CompileShader(name, parameters)));
}

void FrameRecorder::RenderShader(Rml::CompiledShaderHandle shader, Rml::CompiledGeometryHandle geometry,
                                 Rml::Vector2f translation, Rml::TextureHandle texture)
{
  Command& c = push(Op::Shader);
  c.extra = reinterpret_cast<Resource*>(shader);
  c.geometry = reinterpret_cast<const Resource*>(geometry);
  c.texture = reinterpret_cast<const Resource*>(texture);
  c.translation = translation;
  mix(c.extra->serial);
  mix(backend_.shaderContentVersion(c.extra->handle));
  mix(c.geometry->serial);
  mix(c.texture ? c.texture->serial : 0);
  mix(bits(translation.x) << 32 | bits(translation.y));
}

void FrameRecorder::ReleaseShader(Rml::CompiledShaderHandle shader)
{
  release(Kind::Shader, shader);
}

} // namespace shard::ui

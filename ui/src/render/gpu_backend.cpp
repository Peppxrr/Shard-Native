#include "render/gpu_backend.h"

#include "render/image_decode.h"
#include "render/mesh_aa.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/Math.h>
#include <RmlUi/Core/Variant.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace shard::ui {

using Rml::Vector2f;
using Rml::Vector2i;
using Rml::Vector4f;

namespace {

constexpr size_t kScratchCount = 5;
constexpr uint32_t kVertexBytes = 20;
constexpr uint32_t kChunkBytes = 26215 * kVertexBytes; // half a megabyte
static_assert(sizeof(Rml::Vertex) == kVertexBytes);

uint32_t alignUp(uint32_t value, uint32_t step)
{
  return (value + step - 1) / step * step;
}

Vector4f corners(const Rml::Rectanglei& r)
{
  return {static_cast<float>(r.Left()), static_cast<float>(r.Top()), static_cast<float>(r.Right()), static_cast<float>(r.Bottom())};
}

} // namespace

// --- resources ---------------------------------------------------------------

struct GpuBackend::Texture {
  ImagePtr image;
  uint64_t bytes = 0;
};

// Many small meshes share a few buffers: one buffer each would cost more in
// driver bookkeeping than the vertices themselves.
struct GpuBackend::Chunk {
  std::unique_ptr<Buffer> buffer;
  uint32_t size = 0, used = 0;
  struct Range {
    uint32_t offset, size; // whole vertices
  };
  std::vector<Range> free; // sorted and coalesced
};

struct GpuBackend::Geometry {
  Chunk* chunk = nullptr;
  uint32_t offset = 0, size = 0;
  Mesh mesh;
  Vector2f lo, hi;
  // RmlUi's own, unless keepVertices() had to copy them.
  Rml::Span<const Rml::Vertex> vertices;
  Rml::Span<const int> indices;
  Rml::Mesh copy;
  std::unique_ptr<Geometry> feathered;
};

struct GpuBackend::Shader {
  GradientConstants gradient;
  const VideoSurface* video = nullptr; // null: a gradient
  VideoPlanes planes;
};

GpuBackend::GpuBackend() = default;

GpuBackend::~GpuBackend() = default;

void GpuBackend::releaseAll()
{
  releaseTargets();
  // Shaders outlive the device: RmlUi only lets go of them with their element.
  for (Shader* shader : videoShaders_)
    shader->planes = {};
  black_.reset();
  chunks_.clear();
}

// --- targets -----------------------------------------------------------------

GpuBackend::ImagePtr GpuBackend::makeTarget(bool coverage)
{
  ImagePtr target = createTarget(targetWidth_, targetHeight_, coverage);
  target->lastUsed = frameNumber_;
  return target;
}

GpuBackend::Image& GpuBackend::layer(Rml::LayerHandle handle)
{
  return handle == 0 ? *frame_ : *layers_[static_cast<size_t>(handle)];
}

GpuBackend::Image& GpuBackend::scratch(size_t index)
{
  if (!scratch_[index])
    scratch_[index] = makeTarget(false);
  scratch_[index]->lastUsed = frameNumber_;
  return *scratch_[index];
}

GpuBackend::Image& GpuBackend::mask(size_t index)
{
  if (!masks_[index]) {
    masks_[index] = makeTarget(true);
    if (index == activeMask_) {
      maskBounds_ = Rect::FromSize({0, 0});
      maskOutside_ = false;
    }
  }
  masks_[index]->lastUsed = frameNumber_;
  return *masks_[index];
}

void GpuBackend::releaseTargets()
{
  for (auto* list : {&layers_, &scratch_, &masks_})
    for (ImagePtr& target : *list)
      target.reset();
  blendMask_.reset();
  targetWidth_ = targetHeight_ = 0;
}

void GpuBackend::trimTargets()
{
  auto trim = [this](ImagePtr& target) {
    if (target && target->lastUsed + 1 < frameNumber_)
      target.reset();
  };
  for (auto* list : {&layers_, &scratch_, &masks_})
    std::for_each(list->begin(), list->end(), trim);
  trim(blendMask_);
  // A window that shrank keeps oversized targets until it has been still.
  if (targetWidth_ >= width_ + 256 || targetHeight_ >= height_ + 256)
    releaseTargets();
}

uint64_t GpuBackend::layerBytes() const
{
  const uint64_t pixels = static_cast<uint64_t>(targetWidth_) * static_cast<uint64_t>(targetHeight_);
  auto count = [](const std::vector<ImagePtr>& list) {
    return static_cast<uint64_t>(std::count_if(list.begin(), list.end(), [](const ImagePtr& t) { return t != nullptr; }));
  };
  return pixels * ((count(layers_) + count(scratch_) + (blendMask_ ? 1 : 0)) * 4 + count(masks_));
}

uint64_t GpuBackend::geometryBytes() const
{
  uint64_t total = 0;
  for (const auto& chunk : chunks_)
    total += chunk->size;
  return total;
}

// --- state -------------------------------------------------------------------

void GpuBackend::startFrame(Image& target, int width, int height, Rml::Colourb background)
{
  ++frameNumber_;
  width_ = width;
  height_ = height;
  if (width > targetWidth_ || height > targetHeight_) {
    // Grow in steps, so dragging a window edge does not reallocate every
    // target on every pixel.
    const int w = std::max(targetWidth_, static_cast<int>(alignUp(static_cast<uint32_t>(width), 128)));
    const int h = std::max(targetHeight_, static_cast<int>(alignUp(static_cast<uint32_t>(height), 128)));
    releaseTargets();
    targetWidth_ = w;
    targetHeight_ = h;
  }
  frame_ = &target;
  layers_.resize(std::max<size_t>(layers_.size(), 1));
  scratch_.resize(kScratchCount);
  masks_.resize(2);
  layerCount_ = 1;

  projection_ = Rml::Matrix4f::ProjectOrtho(0, static_cast<float>(width), static_cast<float>(height), 0, -10000, 10000);
  transform_ = projection_;
  rotated_ = scissorEnabled_ = maskEnabled_ = false;
  clear(target, Vector4f(background.red / 255.f, background.green / 255.f, background.blue / 255.f, background.alpha / 255.f));
}

GpuBackend::State GpuBackend::meshState(Program program, Image* image)
{
  State state;
  state.target = &layer(layerCount_ - 1);
  state.scissor = region();
  state.program = program;
  state.images[0] = image;
  state.clip = clip();
  return state;
}

void GpuBackend::EnableScissorRegion(bool enable)
{
  scissorEnabled_ = enable;
}

void GpuBackend::SetScissorRegion(Rml::Rectanglei region)
{
  scissor_ = region.Intersect(window());
  scissorEnabled_ = true;
}

void GpuBackend::SetTransform(const Rml::Matrix4f* transform)
{
  transform_ = transform ? projection_ * *transform : projection_;
  rotated_ = transform && isRotated(*transform);
}

// --- geometry ----------------------------------------------------------------

bool GpuBackend::upload(Geometry& geometry, Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices)
{
  const bool wide = vertices.size() > 65535;
  const auto vertexBytes = static_cast<uint32_t>(vertices.size() * kVertexBytes);
  const auto indexBytes = static_cast<uint32_t>(indices.size() * (wide ? 4 : 2));
  const uint32_t bytes = alignUp(vertexBytes + indexBytes, kVertexBytes);

  Chunk* chunk = nullptr;
  uint32_t offset = 0;
  for (auto& candidate : chunks_) {
    auto hole = std::find_if(candidate->free.begin(), candidate->free.end(), [&](const Chunk::Range& r) { return r.size >= bytes; });
    if (hole == candidate->free.end())
      continue;
    chunk = candidate.get();
    offset = hole->offset;
    hole->offset += bytes;
    hole->size -= bytes;
    if (!hole->size)
      candidate->free.erase(hole);
    break;
  }
  if (!chunk) {
    auto fresh = std::make_unique<Chunk>();
    fresh->size = std::max(bytes, kChunkBytes);
    fresh->buffer = createBuffer(fresh->size);
    if (!fresh->buffer)
      return false;
    if (fresh->size > bytes)
      fresh->free.push_back({bytes, fresh->size - bytes});
    chunk = fresh.get();
    chunks_.push_back(std::move(fresh));
  }
  chunk->used += bytes;

  write(*chunk->buffer, offset, vertices.data(), vertexBytes);
  if (wide) {
    write(*chunk->buffer, offset + vertexBytes, indices.data(), indexBytes);
  } else {
    static std::vector<uint16_t> narrow;
    narrow.resize(indices.size());
    for (size_t i = 0; i < indices.size(); ++i)
      narrow[i] = static_cast<uint16_t>(indices[i]);
    write(*chunk->buffer, offset + vertexBytes, narrow.data(), indexBytes);
  }
  geometry.chunk = chunk;
  geometry.offset = offset;
  geometry.size = bytes;
  geometry.mesh = {chunk->buffer.get(), offset / kVertexBytes, offset + vertexBytes, static_cast<uint32_t>(indices.size()), wide};
  geometry.lo = geometry.hi = vertices[0].position;
  for (const Rml::Vertex& v : vertices) {
    geometry.lo = Rml::Math::Min(geometry.lo, v.position);
    geometry.hi = Rml::Math::Max(geometry.hi, v.position);
  }
  return true;
}

void GpuBackend::freeRange(Geometry& geometry)
{
  Chunk* chunk = geometry.chunk;
  if (!chunk)
    return;
  chunk->used -= geometry.size;
  geometry.chunk = nullptr;
  if (!chunk->used) {
    // Keep one empty chunk, or every page switch frees and recreates it.
    const bool another = std::any_of(chunks_.begin(), chunks_.end(), [&](const auto& c) { return c.get() != chunk && !c->used; });
    if (another || chunk->size > kChunkBytes)
      std::erase_if(chunks_, [&](const auto& c) { return c.get() == chunk; });
    else
      chunk->free.assign(1, {0, chunk->size});
    return;
  }
  auto& free = chunk->free;
  auto it = std::lower_bound(free.begin(), free.end(), geometry.offset,
                             [](const Chunk::Range& r, uint32_t offset) { return r.offset < offset; });
  it = free.insert(it, {geometry.offset, geometry.size});
  if (it + 1 != free.end() && it->offset + it->size == (it + 1)->offset) {
    it->size += (it + 1)->size;
    free.erase(it + 1);
  }
  if (it != free.begin() && (it - 1)->offset + (it - 1)->size == it->offset) {
    (it - 1)->size += it->size;
    free.erase(it);
  }
}

Rml::CompiledGeometryHandle GpuBackend::CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices)
{
  if (vertices.empty() || indices.empty() || !needDevice())
    return 0;
  auto geometry = std::make_unique<Geometry>();
  geometry->vertices = vertices;
  geometry->indices = indices;
  static Rml::Mesh smooth;
  const bool ok = antialiasMesh(vertices, indices, smooth) ? upload(*geometry, smooth.vertices, smooth.indices)
                                                           : upload(*geometry, vertices, indices);
  return ok ? reinterpret_cast<uintptr_t>(geometry.release()) : 0;
}

void GpuBackend::keepVertices(Rml::CompiledGeometryHandle handle)
{
  auto* geometry = reinterpret_cast<Geometry*>(handle);
  if (geometry->feathered)
    return; // nobody reads them any more
  geometry->copy.vertices.assign(geometry->vertices.begin(), geometry->vertices.end());
  geometry->copy.indices.assign(geometry->indices.begin(), geometry->indices.end());
  geometry->vertices = geometry->copy.vertices;
  geometry->indices = geometry->copy.indices;
}

void GpuBackend::ReleaseGeometry(Rml::CompiledGeometryHandle handle)
{
  const std::unique_ptr<Geometry> geometry(reinterpret_cast<Geometry*>(handle));
  if (geometry->feathered)
    freeRange(*geometry->feathered);
  freeRange(*geometry);
}

GpuBackend::Geometry* GpuBackend::featherVariant(Geometry& geometry)
{
  if (!geometry.feathered) {
    Rml::Mesh mesh;
    if (!antialiasMesh(geometry.vertices, geometry.indices, mesh))
      featherOutline(geometry.vertices, geometry.indices, 1.f, mesh);
    auto variant = std::make_unique<Geometry>();
    if (!upload(*variant, mesh.vertices, mesh.indices))
      return &geometry;
    geometry.feathered = std::move(variant);
  }
  return geometry.feathered.get();
}

void GpuBackend::drawGeometry(const Geometry& geometry, Vector2f translation, const State& state)
{
  if (!geometry.chunk)
    return;
  DrawConstants values = {};
  setTransform(values, transform_);
  values.translation[0] = translation.x;
  values.translation[1] = translation.y;
  values.masked = state.clip != nullptr;
  constants(Block::Draw, &values, sizeof values);
  drawMesh(state, geometry.mesh);
}

void GpuBackend::RenderGeometry(Rml::CompiledGeometryHandle handle, Vector2f translation, Rml::TextureHandle texture)
{
  auto* geometry = reinterpret_cast<Geometry*>(handle);
  // The pixel grid no longer hides the edges of a rotated box. Glyph quads
  // have a transparent margin and stay as they are.
  if (rotated_ && (!texture || geometry->vertices.size() <= 4))
    geometry = featherVariant(*geometry);
  drawGeometry(*geometry, translation,
               texture ? meshState(Program::Texture, reinterpret_cast<Texture*>(texture)->image.get()) : meshState(Program::Colour));
}

// --- textures ----------------------------------------------------------------

Rml::TextureHandle GpuBackend::keepTexture(ImagePtr image, uint64_t bytes)
{
  if (!image)
    return 0;
  textureBytes_ += bytes;
  return reinterpret_cast<uintptr_t>(new Texture{std::move(image), bytes});
}

Rml::TextureHandle GpuBackend::GenerateTexture(Rml::Span<const Rml::byte> source, Vector2i dimensions)
{
  if (dimensions.x <= 0 || dimensions.y <= 0 || !needDevice())
    return 0;
  return keepTexture(createPicture(dimensions.x, dimensions.y, source.data(), false), source.size());
}

Rml::TextureHandle GpuBackend::LoadTexture(Vector2i& dimensions, const Rml::String& source)
{
  Rml::String bytes;
  PixelImage image;
  if (!Rml::GetFileInterface()->LoadFile(source, bytes) || !decodeImage(bytes.data(), bytes.size(), image) || !needDevice())
    return 0;
  dimensions = {image.width, image.height};
  return keepTexture(createPicture(image.width, image.height, image.rgba.data(), true), image.rgba.size() * 4 / 3);
}

void GpuBackend::ReleaseTexture(Rml::TextureHandle handle)
{
  const std::unique_ptr<Texture> texture(reinterpret_cast<Texture*>(handle));
  textureBytes_ -= texture->bytes;
}

// --- clip mask ---------------------------------------------------------------

void GpuBackend::EnableClipMask(bool enable)
{
  maskEnabled_ = enable;
}

void GpuBackend::clearInside(Image& target, const Rect& part)
{
  const Rect inside = part.Intersect(Rect::FromSize({targetWidth_, targetHeight_}));
  if (inside.Width() > 0 && inside.Height() > 0)
    clear(target, inside);
}

void GpuBackend::RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle handle, Vector2f translation)
{
  auto* geometry = reinterpret_cast<Geometry*>(handle);
  if (rotated_)
    geometry = featherVariant(*geometry);
  Rect bounds = window();
  if (std::memcmp(transform_.data(), projection_.data(), sizeof(float) * 16) == 0) {
    const Vector2f lo = geometry->lo + translation, hi = geometry->hi + translation;
    bounds = Rect::FromCorners({static_cast<int>(std::floor(lo.x)) - 1, static_cast<int>(std::floor(lo.y)) - 1},
                               {static_cast<int>(std::ceil(hi.x)) + 1, static_cast<int>(std::ceil(hi.y)) + 1})
                 .Intersect(window());
  }

  State state;
  // The scissor may change while this mask stays in use, so it must not limit it.
  state.scissor = window();
  using Operation = Rml::ClipMaskOperation;
  if (operation == Operation::Intersect) {
    state.clip = &mask(activeMask_);
    state.target = &mask(1 - activeMask_);
    state.program = Program::MaskIntersect;
    state.blend = Blend::Max;
    clear(*state.target, Vector4f(0.f));
    drawGeometry(*geometry, translation, state);
    activeMask_ = 1 - activeMask_;
    maskBounds_ = maskOutside_ ? bounds : maskBounds_.Intersect(bounds);
    maskOutside_ = false;
  } else {
    const bool inverse = operation == Operation::SetInverse;
    state.target = &mask(activeMask_);
    state.program = Program::MaskDraw;
    state.blend = inverse ? Blend::Subtract : Blend::Max;
    if (inverse || maskOutside_)
      clear(*state.target, Vector4f(inverse ? 1.f : 0.f));
    else
      clearInside(*state.target, maskBounds_); // everything else is zero already
    drawGeometry(*geometry, translation, state);
    maskBounds_ = bounds;
    maskOutside_ = inverse;
  }
}

// --- layers ------------------------------------------------------------------

Rml::LayerHandle GpuBackend::PushLayer()
{
  const size_t handle = layerCount_++;
  if (layers_.size() <= handle)
    layers_.resize(handle + 1);
  if (!layers_[handle])
    layers_[handle] = makeTarget(false);
  else
    clearInside(*layers_[handle], window());
  layers_[handle]->lastUsed = frameNumber_;
  return handle;
}

void GpuBackend::PopLayer()
{
  --layerCount_;
}

void GpuBackend::blit(Image& target, const Rect& at, Image& source, Vector2f sourceMin, Vector2f sourceMax, const Rect& bounds,
                      Program program, Blend blend, BlitConstants& values, Image* second, Image* clip)
{
  values.dst = corners(at);
  values.src = {sourceMin.x, sourceMin.y, sourceMax.x, sourceMax.y};
  values.bounds = corners(bounds);
  values.dstSize = {static_cast<float>(width_), static_cast<float>(height_)};
  values.srcSize = {static_cast<float>(targetWidth_), static_cast<float>(targetHeight_)};
  constants(Block::Blit, &values, sizeof values);
  DrawConstants draw = {};
  draw.masked = clip != nullptr;
  constants(Block::Draw, &draw, sizeof draw);
  drawRect({&target, window(), program, blend, {&source, second}, clip});
}

// Blurs a scratch target in place. Pixels outside `region` count as transparent.
void GpuBackend::blur(Image& image, const Rect& region, float sigma)
{
  int level = 0;
  while (sigma > kMaxBlurSigma && level < 8) {
    sigma *= 0.5f;
    ++level;
  }
  auto pick = [&](const Image* a, const Image* b) -> Image& {
    size_t i = 0;
    while (scratch_[i] && (scratch_[i].get() == a || scratch_[i].get() == b))
      ++i;
    return scratch(i);
  };
  auto extended = [](const Rect& r) {
    return Rect::FromCorners(r.p0 - Vector2i(kBlurRadius + 2), r.p1 + Vector2i(kBlurRadius + 2));
  };

  Image* from = &image;
  Image* to = &pick(from, nullptr);
  Rect at = region;
  for (int i = 0; i < level; ++i) {
    const Rect half = Rect::FromPositionSize(Vector2i(kBlurRadius + 2), {(at.Width() + 1) / 2, (at.Height() + 1) / 2});
    clearInside(*to, extended(half));
    BlitConstants values;
    const Vector2f min(at.p0);
    // The centre of a half-size pixel lands between its four source pixels.
    blit(*to, half, *from, min, min + Vector2f(half.Size()) * 2.f, at, Program::Halve, Blend::Replace, values);
    at = half;
    from = to;
    to = &pick(&image, from);
  }
  if (level == 0) {
    clearInside(*to, extended(region));
    copy(*to, region.p0, image, region);
    from = to;
    to = &pick(&image, from);
  }

  BlitConstants values;
  blurTaps(sigma, values);
  const Vector2f min(at.p0), max(at.p1);
  clearInside(*to, extended(at));
  values.direction = {1, 0};
  blit(*to, at, *from, min, max, at, Program::Blur, Blend::Replace, values);
  Image& last = level == 0 ? image : *from;
  if (level)
    clearInside(last, extended(at));
  values.direction = {0, 1};
  blit(last, at, *to, min, max, at, Program::Blur, Blend::Replace, values);
  if (level) {
    BlitConstants scale;
    const float factor = 1.f / static_cast<float>(1 << level);
    blit(image, region, last, min, min + Vector2f(region.Size()) * factor, at, Program::Scale, Blend::Replace, scale);
  }
}

// Returns the scratch target that holds the filtered image.
size_t GpuBackend::runFilters(Image& source, const Rect& region, Rml::Span<const Rml::CompiledFilterHandle> filters)
{
  // Passes alternate between scratch 0 and 1; a blur borrows up to 3, and 4
  // holds the picture while its shadow is blurred.
  constexpr size_t kPicture = kScratchCount - 1;
  const Vector2f min(region.p0), max(region.p1);
  size_t current = 0;
  bool inScratch = false;
  auto input = [&]() -> Image& { return inScratch ? *scratch_[current] : source; };
  auto output = [&] { return inScratch ? (current + 1) % 2 : size_t{0}; };
  auto pass = [&](Program program, BlitConstants& values, Image* second = nullptr) {
    const size_t next = output();
    blit(scratch(next), region, input(), min, max, region, program, Blend::Replace, values, second);
    current = next;
    inScratch = true;
  };
  for (const Rml::CompiledFilterHandle handle : filters) {
    const Filter& filter = *reinterpret_cast<const Filter*>(handle);
    BlitConstants values;
    switch (filter.type) {
    case Filter::Type::Opacity:
      values.tint = Vector4f(filter.value);
      pass(Program::Copy, values);
      break;
    case Filter::Type::ColourMatrix:
      std::memcpy(values.matrix, filter.matrix, sizeof values.matrix);
      pass(Program::ColourMatrix, values);
      break;
    case Filter::Type::Mask:
      pass(Program::BlendMask, values, blendMask_.get());
      break;
    case Filter::Type::Blur:
      pass(Program::Copy, values);
      if (filter.value >= 0.1f)
        blur(scratch(current), region, filter.value);
      break;
    case Filter::Type::DropShadow: {
      const size_t next = output();
      const bool soft = filter.value >= 0.1f;
      values.tint = filter.colour;
      blit(scratch(next), region, input(), min - filter.offset, max - filter.offset, region, Program::Shadow, Blend::Replace, values);
      Image* picture = &input();
      if (soft && inScratch) {
        copy(scratch(kPicture), region.p0, *picture, region);
        picture = scratch_[kPicture].get();
      }
      if (soft)
        blur(scratch(next), region, filter.value);
      BlitConstants over;
      blit(scratch(next), region, *picture, min, max, region, Program::Copy, Blend::Over, over);
      current = next;
      inScratch = true;
      break;
    }
    }
  }
  if (!inScratch) {
    BlitConstants values;
    pass(Program::Copy, values);
  }
  return current;
}

void GpuBackend::CompositeLayers(Rml::LayerHandle source, Rml::LayerHandle destination, Rml::BlendMode blend,
                                 Rml::Span<const Rml::CompiledFilterHandle> filters)
{
  const Rect at = region();
  if (at.Width() <= 0 || at.Height() <= 0)
    return;
  // Opacity at the end of the chain costs nothing in the final blit.
  BlitConstants values;
  size_t count = filters.size();
  auto filter = [&](size_t i) { return reinterpret_cast<const Filter*>(filters[i]); };
  while (count && filter(count - 1)->type == Filter::Type::Opacity)
    values.tint = values.tint * filter(--count)->value;

  Image* image = &layer(source);
  if (count || source == destination)
    image = scratch_[runFilters(*image, at, {filters.data(), count})].get();
  const bool replace = blend == Rml::BlendMode::Replace;
  blit(layer(destination), at, *image, Vector2f(at.p0), Vector2f(at.p1), at, replace ? Program::Replace : Program::Copy,
       replace ? Blend::KeepUnderMask : Blend::Over, values, nullptr, clip());
}

Rml::TextureHandle GpuBackend::SaveLayerAsTexture()
{
  const Rect from = region();
  if (from.Width() <= 0 || from.Height() <= 0)
    return 0;
  ImagePtr image = createPicture(from.Width(), from.Height(), nullptr, false);
  if (image)
    copy(*image, {0, 0}, layer(layerCount_ - 1), from);
  return keepTexture(std::move(image), static_cast<uint64_t>(from.Width()) * static_cast<uint64_t>(from.Height()) * 4);
}

Rml::CompiledFilterHandle GpuBackend::SaveLayerAsMaskImage()
{
  if (!blendMask_)
    blendMask_ = makeTarget(false);
  blendMask_->lastUsed = frameNumber_;
  const Rect from = region();
  if (from.Width() > 0 && from.Height() > 0)
    copy(*blendMask_, from.p0, layer(layerCount_ - 1), from);
  auto filter = std::make_unique<Filter>();
  filter->type = Filter::Type::Mask;
  return reinterpret_cast<uintptr_t>(filter.release());
}

Rml::CompiledFilterHandle GpuBackend::CompileFilter(const Rml::String& name, const Rml::Dictionary& parameters)
{
  return reinterpret_cast<uintptr_t>(compileFilter(name, parameters).release());
}

void GpuBackend::ReleaseFilter(Rml::CompiledFilterHandle filter)
{
  delete reinterpret_cast<Filter*>(filter);
}

// --- shaders -----------------------------------------------------------------

Rml::CompiledShaderHandle GpuBackend::CompileShader(const Rml::String& name, const Rml::Dictionary& parameters)
{
  auto shader = std::make_unique<Shader>();
  if (name == "shard-video") {
    shader->video = static_cast<const VideoSurface*>(Rml::Get(parameters, "surface", static_cast<void*>(nullptr)));
    if (!shader->video)
      return 0;
    videoShaders_.push_back(shader.get());
  } else if (!compileGradient(name, parameters, shader->gradient)) {
    return 0;
  }
  return reinterpret_cast<uintptr_t>(shader.release());
}

void GpuBackend::ReleaseShader(Rml::CompiledShaderHandle handle)
{
  const std::unique_ptr<Shader> shader(reinterpret_cast<Shader*>(handle));
  if (shader->video) {
    std::erase(videoShaders_, shader.get());
    forgetVideo();
  }
}

uint64_t GpuBackend::shaderContentVersion(Rml::CompiledShaderHandle handle) const
{
  const auto* shader = reinterpret_cast<const Shader*>(handle);
  return shader->video ? shader->video->version() : 0;
}

void GpuBackend::RenderShader(Rml::CompiledShaderHandle handle, Rml::CompiledGeometryHandle geometry, Vector2f translation,
                              Rml::TextureHandle)
{
  Shader& shader = *reinterpret_cast<Shader*>(handle);
  State state = meshState(Program::Gradient);
  if (!shader.video)
    constants(Block::Effect, &shader.gradient, sizeof shader.gradient);
  else if (!prepareVideo(shader, state))
    return;
  auto* g = reinterpret_cast<Geometry*>(geometry);
  drawGeometry(rotated_ ? *featherVariant(*g) : *g, translation, state);
}

bool GpuBackend::prepareVideo(Shader& shader, State& state)
{
  const media::VideoFrame& frame = shader.video->frame();
  const bool deep = frame.format == media::FrameFormat::P010;
  const bool yuv = deep || frame.format == media::FrameFormat::Nv12;
  if (shader.video->empty() || frame.blank || frame.format == media::FrameFormat::None || frame.width <= 0 || frame.height <= 0) {
    if (!black_ && (black_ = createPlane(Format::Rgba, 1, 1))) {
      const uint8_t pixel[4] = {0, 0, 0, 255};
      updatePlane(*black_, Format::Rgba, 1, 1, pixel, sizeof pixel);
    }
    const VideoConstants plain;
    constants(Block::Effect, &plain, sizeof plain);
    state.images[0] = black_.get();
    state.program = Program::VideoRgb;
    return black_ != nullptr;
  }

  Vector2f size(static_cast<float>(frame.width), static_cast<float>(frame.height));
  VideoPlanes& planes = shader.planes;
  const uint64_t version = shader.video->version();
  if (!importVideo(frame, version, planes, state.images, size)) {
    if (!frame.planes[0] || (yuv && !frame.planes[1]))
      return false;
    if (!planes.images[0] || planes.width != frame.width || planes.height != frame.height || planes.format != frame.format) {
      planes = {};
      planes.width = frame.width;
      planes.height = frame.height;
      planes.format = frame.format;
    }
    const Format formats[2] = {!yuv ? Format::Bgra : deep ? Format::R16 : Format::R8, deep ? Format::Rg16 : Format::Rg8};
    for (int i = 0; i < (yuv ? 2 : 1) && planes.version != version; ++i) {
      const int w = i ? (frame.width + 1) / 2 : frame.width, h = i ? (frame.height + 1) / 2 : frame.height;
      if (!planes.images[i] && !(planes.images[i] = createPlane(formats[i], w, h)))
        return false;
      updatePlane(*planes.images[i], formats[i], w, h, frame.planes[i], frame.strides[i]);
    }
    planes.version = version;
    state.images[0] = planes.images[0].get();
    state.images[1] = planes.images[1].get();
  }
  const VideoConstants values = videoConstants(frame, size);
  constants(Block::Effect, &values, sizeof values);
  state.program = yuv ? Program::VideoYuv : Program::VideoRgb;
  return true;
}

} // namespace shard::ui

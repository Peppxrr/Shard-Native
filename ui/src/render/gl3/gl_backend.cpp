#include "render/gl3/gl_backend.h"

#include "render/gl3/gl_shaders.h"

#include <RmlUi/Core/Log.h>
#include <RmlUi/Core/Vertex.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <utility>

namespace shard::ui {

namespace {

constexpr GLuint kClipUnit = 2, kEditUnit = 3;
enum Sampler { Repeat, Border, Clamp };

struct PixelFormat {
  GLint internal;
  GLenum format, type;
  int bytes;
};
// In the order of GpuBackend::Format.
constexpr PixelFormat kFormats[] = {
    {GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4}, {GL_RGBA8, GL_BGRA, GL_UNSIGNED_BYTE, 4}, {GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1},
    {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2},     {GL_R16, GL_RED, GL_UNSIGNED_SHORT, 2},   {GL_RG16, GL_RG, GL_UNSIGNED_SHORT, 4},
};

const void* offsetPointer(size_t bytes) { return reinterpret_cast<const void*>(bytes); }

} // namespace

GlBackend::GlBackend() = default;

GlBackend::~GlBackend()
{
  detach();
}

GlBackend::Surface::~Surface()
{
  // Drivers give the same names out again, so nothing may remember them.
  for (Unit& unit : owner.units_)
    if (unit.texture == texture)
      unit = {};
  if (owner.target_ == framebuffer)
    owner.target_ = 0;
  owner.gl_.DeleteTextures(1, &texture);
  if (framebuffer)
    owner.gl_.DeleteFramebuffers(1, &framebuffer);
}

GlBackend::VertexBuffer::~VertexBuffer()
{
  if (owner.vertices_ == name)
    owner.vertices_ = 0;
  owner.gl_.DeleteBuffers(1, &name);
}

bool GlBackend::attach(std::string& error)
{
  static_assert(std::size(kFormats) == static_cast<size_t>(Format::Rg16) + 1);
  static_assert(std::size(glsl::kMains) == static_cast<size_t>(Program::Count));
  if (std::string missing; !gl_.load(missing)) {
    error = "this OpenGL driver has no " + missing;
    return false;
  }
  attached_ = true;
  dmaBufs_.load();

  const char* mesh[] = {glsl::kBlocks, glsl::kMeshVertex};
  const char* rect[] = {glsl::kBlocks, glsl::kRectVertex};
  vertexShaders_[0] = compile(GL_VERTEX_SHADER, mesh, 2, error);
  vertexShaders_[1] = compile(GL_VERTEX_SHADER, rect, 2, error);
  // Every page needs these two. The others are made when they are first used.
  for (const Program program : {Program::Colour, Program::Texture})
    if (!vertexShaders_[0] || !vertexShaders_[1] || !(programs_[static_cast<size_t>(program)] = link(program, error))) {
      detach();
      return false;
    }

  gl_.GenBuffers(static_cast<GLsizei>(std::size(blocks_)), blocks_);
  gl_.GenVertexArrays(2, arrays_);
  gl_.BindVertexArray(arrays_[0]);
  for (GLuint i = 0; i < 3; ++i)
    gl_.EnableVertexAttribArray(i);

  gl_.GenSamplers(3, samplers_);
  const GLint wraps[] = {GL_REPEAT, GL_CLAMP_TO_BORDER, GL_CLAMP_TO_EDGE};
  for (size_t i = 0; i < 3; ++i) {
    gl_.SamplerParameteri(samplers_[i], GL_TEXTURE_WRAP_S, wraps[i]);
    gl_.SamplerParameteri(samplers_[i], GL_TEXTURE_WRAP_T, wraps[i]);
    gl_.SamplerParameteri(samplers_[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    gl_.SamplerParameteri(samplers_[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    const float zero[4] = {};
    gl_.SamplerParameterfv(samplers_[i], GL_TEXTURE_BORDER_COLOR, zero);
  }

  gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
  gl_.Enable(GL_BLEND);
  gl_.Enable(GL_SCISSOR_TEST);
  gl_.Enable(GL_DEPTH_CLAMP); // perspective may leave the depth range, which nothing uses
  forgetBindings();
  return true;
}

void GlBackend::detach()
{
  if (!attached_)
    return;
  releaseAll();
  for (GLuint& program : programs_)
    gl_.DeleteProgram(std::exchange(program, 0));
  for (GLuint& shader : vertexShaders_)
    gl_.DeleteShader(std::exchange(shader, 0));
  std::fill(std::begin(broken_), std::end(broken_), false);
  gl_.DeleteBuffers(static_cast<GLsizei>(std::size(blocks_)), blocks_);
  gl_.DeleteSamplers(3, samplers_);
  gl_.DeleteVertexArrays(2, arrays_);
  dmaBufs_ = {};
  attached_ = false;
}

void GlBackend::forgetBindings()
{
  std::fill(std::begin(units_), std::end(units_), Unit{});
  target_ = array_ = vertices_ = 0;
  scissor_ = Rect::FromSize({-1, -1});
  program_ = Program::Count;
  blend_ = Blend::Count;
}

// --- shaders -----------------------------------------------------------------

GLuint GlBackend::compile(GLenum stage, const char* const* parts, GLsizei count, std::string& error)
{
  const GLuint shader = gl_.CreateShader(stage);
  gl_.ShaderSource(shader, count, parts, nullptr);
  gl_.CompileShader(shader);
  GLint ok = 0;
  gl_.GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (ok)
    return shader;
  std::array<char, 1024> text = {};
  gl_.GetShaderInfoLog(shader, static_cast<GLsizei>(text.size()), nullptr, text.data());
  error = std::string("shader: ") + text.data();
  gl_.DeleteShader(shader);
  return 0;
}

GLuint GlBackend::link(Program program, std::string& error)
{
  const std::string body = std::string("void main() { ") + glsl::kMains[static_cast<size_t>(program)] + " }\n";
  const char* parts[] = {glsl::kBlocks, program == Program::Replace ? "#define KEEP\n" : "", glsl::kFragment, body.c_str()};
  const GLuint fragment = compile(GL_FRAGMENT_SHADER, parts, 4, error);
  if (!fragment)
    return 0;
  const GLuint name = gl_.CreateProgram();
  gl_.AttachShader(name, vertexShaders_[program >= Program::Copy]);
  gl_.AttachShader(name, fragment);
  gl_.LinkProgram(name);
  gl_.DeleteShader(fragment); // the program keeps it
  GLint ok = 0;
  gl_.GetProgramiv(name, GL_LINK_STATUS, &ok);
  if (!ok) {
    std::array<char, 1024> text = {};
    gl_.GetProgramInfoLog(name, static_cast<GLsizei>(text.size()), nullptr, text.data());
    error = std::string("shader program: ") + text.data();
    gl_.DeleteProgram(name);
    return 0;
  }
  const std::pair<const char*, Block> blocks[] = {
      {"Draw", Block::Draw}, {"Gradient", Block::Effect}, {"Video", Block::Effect}, {"Blit", Block::Blit}};
  for (const auto& [block, binding] : blocks)
    if (const GLuint index = gl_.GetUniformBlockIndex(name, block); index != GL_INVALID_INDEX)
      gl_.UniformBlockBinding(name, index, static_cast<GLuint>(binding));
  gl_.UseProgram(name);
  program_ = Program::Count;
  const std::pair<const char*, GLuint> images[] = {{"image", 0}, {"second", 1}, {"clipMask", kClipUnit}};
  for (const auto& [image, unit] : images)
    gl_.Uniform1i(gl_.GetUniformLocation(name, image), static_cast<GLint>(unit)); // one it does not have is ignored
  return name;
}

bool GlBackend::use(Program program)
{
  if (program == program_)
    return true;
  const auto i = static_cast<size_t>(program);
  if (!programs_[i] && !broken_[i]) {
    std::string error;
    programs_[i] = link(program, error);
    broken_[i] = !programs_[i];
    if (broken_[i])
      Rml::Log::Message(Rml::Log::LT_ERROR, "OpenGL %s", error.c_str());
  }
  if (broken_[i])
    return false;
  gl_.UseProgram(programs_[i]);
  program_ = program;
  return true;
}

// --- bindings ----------------------------------------------------------------

void GlBackend::bindTarget(const Surface& surface)
{
  if (target_ == surface.framebuffer)
    return;
  target_ = surface.framebuffer;
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, target_);
}

void GlBackend::bindImage(GLuint unit, const Image* image, GLuint sampler)
{
  const GLuint texture = static_cast<const Surface*>(image)->texture;
  Unit& now = units_[unit];
  if (now.texture != texture) {
    now.texture = texture;
    gl_.ActiveTexture(GL_TEXTURE0 + unit);
    gl_.BindTexture(GL_TEXTURE_2D, texture);
  }
  if (now.sampler != sampler) {
    now.sampler = sampler;
    gl_.BindSampler(unit, sampler);
  }
}

void GlBackend::editTexture(GLuint texture)
{
  gl_.ActiveTexture(GL_TEXTURE0 + kEditUnit);
  gl_.BindTexture(GL_TEXTURE_2D, texture);
}

void GlBackend::setScissor(const Rect& rect)
{
  if (rect == scissor_)
    return;
  scissor_ = rect;
  gl_.Scissor(rect.Left(), rect.Top(), std::max(0, rect.Width()), std::max(0, rect.Height()));
}

void GlBackend::useVertices(GLuint array)
{
  if (array_ == array)
    return;
  array_ = array;
  gl_.BindVertexArray(array);
}

bool GlBackend::apply(const State& state)
{
  if (!use(state.program))
    return false;
  bindTarget(static_cast<const Surface&>(*state.target));
  setScissor(state.scissor);
  if (state.blend != blend_) {
    blend_ = state.blend;
    const GLenum op = blend_ == Blend::Max ? GL_MAX : GL_FUNC_ADD;
    gl_.BlendEquation(op);
    switch (blend_) {
    case Blend::Over: gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA); break;
    case Blend::Replace: gl_.BlendFuncSeparate(GL_ONE, GL_ZERO, GL_ONE, GL_ZERO); break;
    case Blend::KeepUnderMask: gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC1_COLOR, GL_ONE, GL_ONE_MINUS_SRC1_ALPHA); break;
    case Blend::Subtract: gl_.BlendFuncSeparate(GL_ZERO, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE_MINUS_SRC_ALPHA); break;
    case Blend::Max:
    case Blend::Count: break;
    }
  }
  const bool video = state.program == Program::VideoYuv || state.program == Program::VideoRgb;
  const bool rect = state.program >= Program::Copy;
  const GLuint sampler = samplers_[video ? Clamp : rect ? Border : Repeat];
  for (GLuint i = 0; i < 2; ++i)
    if (state.images[i])
      bindImage(i, state.images[i], sampler);
  if (state.clip)
    bindImage(kClipUnit, state.clip, samplers_[Clamp]);
  return true;
}

// --- resources ---------------------------------------------------------------

// Of calls before the one that is checked.
void GlBackend::clearErrors()
{
  for (int i = 0; i < 16 && gl_.GetError() != GL_NO_ERROR; ++i) {
  }
}

std::unique_ptr<GlBackend::Surface> GlBackend::createSurface(int width, int height, Format format, const void* pixels)
{
  const PixelFormat& f = kFormats[static_cast<size_t>(format)];
  auto out = std::make_unique<Surface>(*this);
  out->width = width;
  out->height = height;
  gl_.GenTextures(1, &out->texture);
  editTexture(out->texture);
  gl_.TexImage2D(GL_TEXTURE_2D, 0, f.internal, width, height, 0, f.format, f.type, pixels);
  gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
  return out;
}

bool GlBackend::makeTarget(Surface& surface)
{
  gl_.GenFramebuffers(1, &surface.framebuffer);
  bindTarget(surface);
  gl_.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, surface.texture, 0);
  return gl_.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

GpuBackend::ImagePtr GlBackend::createTarget(int width, int height, bool coverage)
{
  auto target = createSurface(width, height, coverage ? Format::R8 : Format::Rgba, nullptr);
  makeTarget(*target);
  clear(*target, Rml::Vector4f(0.f));
  return target;
}

GpuBackend::ImagePtr GlBackend::createPicture(int width, int height, const void* rgba, bool mipmaps)
{
  clearErrors();
  auto picture = createSurface(width, height, Format::Rgba, rgba);
  if (gl_.GetError() != GL_NO_ERROR)
    return nullptr; // too large
  if (mipmaps) {
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000); // all there are
    gl_.GenerateMipmap(GL_TEXTURE_2D);
  }
  return picture;
}

GpuBackend::ImagePtr GlBackend::createPlane(Format format, int width, int height)
{
  clearErrors();
  auto plane = createSurface(width, height, format, nullptr);
  return gl_.GetError() == GL_NO_ERROR ? std::move(plane) : nullptr;
}

void GlBackend::updatePlane(Image& plane, Format format, int width, int height, const uint8_t* data, int stride)
{
  const PixelFormat& f = kFormats[static_cast<size_t>(format)];
  editTexture(static_cast<Surface&>(plane).texture);
  if (stride >= width * f.bytes && stride % f.bytes == 0) {
    gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, stride / f.bytes);
    gl_.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, f.format, f.type, data);
    gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    return;
  }
  for (int y = 0; y < height; ++y)
    gl_.TexSubImage2D(GL_TEXTURE_2D, 0, 0, y, width, 1, f.format, f.type, data + static_cast<ptrdiff_t>(stride) * y);
}

// The copy target leaves the vertex arrays alone.
std::unique_ptr<GpuBackend::Buffer> GlBackend::createBuffer(uint32_t bytes)
{
  auto out = std::make_unique<VertexBuffer>(*this);
  clearErrors();
  gl_.GenBuffers(1, &out->name);
  gl_.BindBuffer(GL_COPY_WRITE_BUFFER, out->name);
  gl_.BufferData(GL_COPY_WRITE_BUFFER, bytes, nullptr, GL_DYNAMIC_DRAW);
  return gl_.GetError() == GL_NO_ERROR ? std::move(out) : nullptr;
}

void GlBackend::write(Buffer& buffer, uint32_t offset, const void* data, uint32_t bytes)
{
  gl_.BindBuffer(GL_COPY_WRITE_BUFFER, static_cast<VertexBuffer&>(buffer).name);
  gl_.BufferSubData(GL_COPY_WRITE_BUFFER, offset, bytes, data);
}

void GlBackend::clear(Image& target, Rml::Vector4f value)
{
  const auto& surface = static_cast<Surface&>(target);
  const float colour[4] = {value.x, value.y, value.z, value.w};
  bindTarget(surface);
  setScissor(Rect::FromSize({surface.width, surface.height}));
  gl_.ClearBufferfv(GL_COLOR, 0, colour);
}

void GlBackend::clear(Image& target, const Rect& part)
{
  const float zero[4] = {};
  bindTarget(static_cast<Surface&>(target));
  setScissor(part);
  gl_.ClearBufferfv(GL_COLOR, 0, zero);
}

void GlBackend::copy(Image& to, Rml::Vector2i at, Image& from, const Rect& part)
{
  gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<Surface&>(from).framebuffer);
  editTexture(static_cast<Surface&>(to).texture);
  gl_.CopyTexSubImage2D(GL_TEXTURE_2D, 0, at.x, at.y, part.Left(), part.Top(), part.Width(), part.Height());
}

void GlBackend::constants(Block block, const void* data, size_t bytes)
{
  // Fresh memory each time: earlier draws may still read the old values.
  gl_.BindBufferBase(GL_UNIFORM_BUFFER, static_cast<GLuint>(block), blocks_[static_cast<size_t>(block)]);
  gl_.BufferData(GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(bytes), data, GL_STREAM_DRAW);
}

// --- frames ------------------------------------------------------------------

std::unique_ptr<GlBackend::Surface> GlBackend::createFrame(int width, int height)
{
  auto frame = createSurface(width, height, Format::Rgba, nullptr);
  return makeTarget(*frame) ? std::move(frame) : nullptr;
}

void GlBackend::beginFrame(Surface& target, Rml::Colourb background)
{
  forgetBindings();
  gl_.Viewport(0, 0, target.width, target.height);
  startFrame(target, target.width, target.height, background);
}

void GlBackend::show(Surface& frame)
{
  gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, frame.framebuffer);
  gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
  target_ = 0;
  gl_.Disable(GL_SCISSOR_TEST);
  // Windows have their first row at the bottom.
  gl_.BlitFramebuffer(0, 0, frame.width, frame.height, 0, frame.height, frame.width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  gl_.Enable(GL_SCISSOR_TEST);
}

void GlBackend::read(Surface& frame, PixelImage& out)
{
  out.width = frame.width;
  out.height = frame.height;
  out.rgba.resize(static_cast<size_t>(frame.width) * static_cast<size_t>(frame.height) * 4);
  gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, frame.framebuffer);
  gl_.ReadPixels(0, 0, frame.width, frame.height, GL_RGBA, GL_UNSIGNED_BYTE, out.rgba.data());
}

void GlBackend::drawMesh(const State& state, const Mesh& mesh)
{
  if (!apply(state))
    return;
  useVertices(arrays_[0]);
  if (const GLuint name = static_cast<VertexBuffer*>(mesh.buffer)->name; name != vertices_) {
    vertices_ = name;
    constexpr GLsizei stride = sizeof(Rml::Vertex);
    gl_.BindBuffer(GL_ARRAY_BUFFER, name);
    gl_.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, name);
    gl_.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, stride, offsetPointer(offsetof(Rml::Vertex, position)));
    gl_.VertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, offsetPointer(offsetof(Rml::Vertex, colour)));
    gl_.VertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, offsetPointer(offsetof(Rml::Vertex, tex_coord)));
  }
  gl_.DrawElementsBaseVertex(GL_TRIANGLES, static_cast<GLsizei>(mesh.indexCount), mesh.wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT,
                             offsetPointer(mesh.indexOffset), static_cast<GLint>(mesh.firstVertex));
}

void GlBackend::drawRect(const State& state)
{
  if (!apply(state))
    return;
  useVertices(arrays_[1]);
  gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// --- video -------------------------------------------------------------------

bool GlBackend::importVideo(const media::VideoFrame& frame, uint64_t version, VideoPlanes& keep, Image* (&images)[2], Rml::Vector2f&)
{
  if (frame.dmabufFd[0] < 0)
    return false;
  if (keep.version != version || !keep.images[0]) {
    keep = {};
    for (int i = 0; i < 2; ++i) {
      auto plane = std::make_unique<Surface>(*this);
      gl_.GenTextures(1, &plane->texture);
      editTexture(plane->texture);
      std::string error;
      if (!dmaBufs_.import(frame, i, error)) {
        Rml::Log::Message(Rml::Log::LT_WARNING, "Decoded video cannot be shown without a copy: %s", error.c_str());
        keep = {};
        refused_ = true;
        return false;
      }
      gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
      keep.images[i] = std::move(plane);
    }
    keep.version = version;
  }
  images[0] = keep.images[0].get();
  images[1] = keep.images[1].get();
  return true;
}

} // namespace shard::ui

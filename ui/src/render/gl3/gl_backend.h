// The graphics operations of GpuBackend in OpenGL 3.3 core. Knows nothing about
// windows: gl_renderer.cpp owns the context, which must be current in every
// call, and the frames.
#pragma once

#include "render/gl3/egl.h"
#include "render/gl3/gl_functions.h"
#include "render/gpu_backend.h"
#include "render/renderer.h"

#include <string>
#include <utility>

namespace shard::ui {

class GlBackend final : public GpuBackend {
public:
  // A texture, with a framebuffer if it can be drawn to.
  struct Surface : Image {
    explicit Surface(GlBackend& backend) : owner(backend) {}
    ~Surface() override;
    GlBackend& owner;
    GLuint texture = 0, framebuffer = 0;
    int width = 0, height = 0;
  };

  GlBackend();
  ~GlBackend() override;

  bool attach(std::string& error);
  // Drops every object. RmlUi's own handles must have been released.
  void detach();

  // Frames are drawn to textures, because filters of the page read them.
  std::unique_ptr<Surface> createFrame(int width, int height);
  void beginFrame(Surface& target, Rml::Colourb background);
  // Puts the frame into the window the context is current in.
  void show(Surface& frame);
  void read(Surface& frame, PixelImage& out);

  const Gl& gl() const { return gl_; }
  bool importsDmaBufs() const { return dmaBufs_.available(); }
  // Once, after a decoder surface that the driver would not take.
  bool takeRefusal() { return std::exchange(refused_, false); }

private:
  struct VertexBuffer : Buffer {
    explicit VertexBuffer(GlBackend& backend) : owner(backend) {}
    ~VertexBuffer() override;
    GlBackend& owner;
    GLuint name = 0;
  };

  ImagePtr createTarget(int width, int height, bool coverage) override;
  ImagePtr createPicture(int width, int height, const void* rgba, bool mipmaps) override;
  ImagePtr createPlane(Format format, int width, int height) override;
  void updatePlane(Image& plane, Format format, int width, int height, const uint8_t* data, int stride) override;
  std::unique_ptr<Buffer> createBuffer(uint32_t bytes) override;
  void write(Buffer& buffer, uint32_t offset, const void* data, uint32_t bytes) override;
  void clear(Image& target, Rml::Vector4f value) override;
  void clear(Image& target, const Rect& part) override;
  void copy(Image& to, Rml::Vector2i at, Image& from, const Rect& part) override;
  void constants(Block block, const void* data, size_t bytes) override;
  void drawMesh(const State& state, const Mesh& mesh) override;
  void drawRect(const State& state) override;
  bool importVideo(const media::VideoFrame& frame, uint64_t version, VideoPlanes& keep, Image* (&images)[2],
                   Rml::Vector2f& size) override;

  std::unique_ptr<Surface> createSurface(int width, int height, Format format, const void* pixels);
  bool makeTarget(Surface& surface);
  void clearErrors();
  GLuint compile(GLenum stage, const char* const* parts, GLsizei count, std::string& error);
  GLuint link(Program program, std::string& error);
  bool use(Program program);
  bool apply(const State& state);
  void bindTarget(const Surface& surface);
  void bindImage(GLuint unit, const Image* image, GLuint sampler);
  void editTexture(GLuint texture); // on a unit no program looks at
  void setScissor(const Rect& rect);
  void useVertices(GLuint array);
  void forgetBindings();

  Gl gl_;
  DmaBufs dmaBufs_;
  bool attached_ = false, refused_ = false;
  GLuint programs_[static_cast<size_t>(Program::Count)] = {};
  bool broken_[static_cast<size_t>(Program::Count)] = {};
  GLuint vertexShaders_[2] = {}; // meshes, rectangles
  GLuint blocks_[static_cast<size_t>(Block::Count)] = {};
  GLuint samplers_[3] = {}; // repeat, transparent outside, clamp
  GLuint arrays_[2] = {};   // meshes, nothing

  // What the context has now.
  struct Unit {
    GLuint texture = 0, sampler = 0;
  };
  Unit units_[3];
  GLuint target_ = 0, array_ = 0, vertices_ = 0;
  Rect scissor_;
  Program program_ = Program::Count;
  Blend blend_ = Blend::Count;
};

} // namespace shard::ui

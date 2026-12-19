// Draws what RmlUi asks for: layers, soft clip masks, filters, gradients and
// video. All of that is decided here, in terms of a few operations every
// graphics API has, so the pictures are the same on each of them.
#pragma once

#include "render/effects.h"
#include "render/recorder.h"
#include "render/video_surface.h"

#include <functional>
#include <memory>
#include <vector>

namespace shard::ui {

class GpuBackend : public RenderBackend {
public:
  GpuBackend();
  ~GpuBackend() override;

  // Asked before RmlUi creates something. Returns true with a device attached.
  std::function<bool()> needDevice;

  // Frees layers, masks and filter targets that recent frames did not touch.
  virtual void trimTargets();

  uint64_t layerBytes() const;
  uint64_t textureBytes() const { return textureBytes_; }
  uint64_t geometryBytes() const;

  uint64_t shaderContentVersion(Rml::CompiledShaderHandle shader) const override;
  void keepVertices(Rml::CompiledGeometryHandle geometry) override;

  Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices) override;
  void RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation, Rml::TextureHandle texture) override;
  void ReleaseGeometry(Rml::CompiledGeometryHandle geometry) override;
  Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) override;
  Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte> source, Rml::Vector2i dimensions) override;
  void ReleaseTexture(Rml::TextureHandle texture) override;
  void EnableScissorRegion(bool enable) override;
  void SetScissorRegion(Rml::Rectanglei region) override;
  void EnableClipMask(bool enable) override;
  void RenderToClipMask(Rml::ClipMaskOperation operation, Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation) override;
  void SetTransform(const Rml::Matrix4f* transform) override;
  Rml::LayerHandle PushLayer() override;
  void CompositeLayers(Rml::LayerHandle source, Rml::LayerHandle destination, Rml::BlendMode blend,
                       Rml::Span<const Rml::CompiledFilterHandle> filters) override;
  void PopLayer() override;
  Rml::TextureHandle SaveLayerAsTexture() override;
  Rml::CompiledFilterHandle SaveLayerAsMaskImage() override;
  Rml::CompiledFilterHandle CompileFilter(const Rml::String& name, const Rml::Dictionary& parameters) override;
  void ReleaseFilter(Rml::CompiledFilterHandle filter) override;
  Rml::CompiledShaderHandle CompileShader(const Rml::String& name, const Rml::Dictionary& parameters) override;
  void RenderShader(Rml::CompiledShaderHandle shader, Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                    Rml::TextureHandle texture) override;
  void ReleaseShader(Rml::CompiledShaderHandle shader) override;

protected:
  // Colours are premultiplied and blended in sRGB space, as in web browsers, so
  // every target and texture holds plain 8-bit values. Row zero is the top one.
  using Rect = Rml::Rectanglei;
  enum class Format : uint8_t { Rgba, Bgra, R8, Rg8, R16, Rg16 };
  struct Image {
    virtual ~Image() = default;
    uint64_t lastUsed = 0; // frame number
  };
  using ImagePtr = std::unique_ptr<Image>;
  struct Buffer {
    virtual ~Buffer() = default;
  };

  // How images[0] is sampled follows from the program: Texture repeats and uses
  // the mipmaps, Blur and Scale find nothing outside, video repeats its edge.
  // The others read single texels.
  enum class Program : uint8_t {
    Colour, Texture, MaskDraw, MaskIntersect, Gradient, VideoYuv, VideoRgb, // meshes
    Copy, Replace, ColourMatrix, BlendMask, Shadow, Halve, Blur, Scale,     // rectangles
    Count
  };
  enum class Blend : uint8_t {
    Over,
    Replace,
    KeepUnderMask, // the shader's second output says how much of the target goes
    Max,
    Subtract, // the target loses the alpha of the source
    Count
  };
  // DrawConstants; GradientConstants or VideoConstants; BlitConstants.
  enum class Block : uint8_t { Draw, Effect, Blit, Count };
  struct State {
    Image* target = nullptr;
    Rect scissor;
    Program program = Program::Copy;
    Blend blend = Blend::Over;
    Image* images[2] = {};
    Image* clip = nullptr; // coverage, for the programs that look at it
  };
  struct Mesh {
    Buffer* buffer = nullptr;
    uint32_t firstVertex = 0, indexOffset = 0, indexCount = 0; // the offset is in bytes
    bool wide = false;                                         // 32-bit indices
  };
  // What a video shader keeps between frames.
  struct VideoPlanes {
    ImagePtr images[2];
    int width = 0, height = 0;
    media::FrameFormat format = media::FrameFormat::None;
    uint64_t version = 0; // of the surface; 0: nothing yet
  };

  // Transparent, to draw to and to read from. Never null.
  virtual ImagePtr createTarget(int width, int height, bool coverage) = 0;
  // The others may fail. Without `rgba` the content comes from copy().
  virtual ImagePtr createPicture(int width, int height, const void* rgba, bool mipmaps) = 0;
  virtual ImagePtr createPlane(Format format, int width, int height) = 0;
  virtual void updatePlane(Image& plane, Format format, int width, int height, const uint8_t* data, int stride) = 0;
  virtual std::unique_ptr<Buffer> createBuffer(uint32_t bytes) = 0;
  virtual void write(Buffer& buffer, uint32_t offset, const void* data, uint32_t bytes) = 0;
  virtual void clear(Image& target, Rml::Vector4f value) = 0;
  virtual void clear(Image& target, const Rect& part) = 0; // to transparent
  virtual void copy(Image& to, Rml::Vector2i at, Image& from, const Rect& part) = 0;
  virtual void constants(Block block, const void* data, size_t bytes) = 0;
  virtual void drawMesh(const State& state, const Mesh& mesh) = 0;
  virtual void drawRect(const State& state) = 0;
  // For a decoder surface that can be sampled without a copy in system memory:
  // sets `images` and makes `size` that of the whole surface. Returns false if
  // the frame is not one.
  virtual bool importVideo(const media::VideoFrame& frame, uint64_t version, VideoPlanes& keep, Image* (&images)[2],
                           Rml::Vector2f& size) = 0;
  // A video was closed: do not keep its decoder surfaces alive.
  virtual void forgetVideo() {}

  // `target` takes the place of layer zero.
  void startFrame(Image& target, int width, int height, Rml::Colourb background);
  // Drops everything on the device. RmlUi's own handles must have been released.
  void releaseAll();

  uint64_t frameNumber_ = 0;
  int width_ = 0, height_ = 0;

private:
  struct Texture;
  struct Geometry;
  struct Chunk;
  struct Shader;

  ImagePtr makeTarget(bool coverage);
  void releaseTargets();
  Image& layer(Rml::LayerHandle handle);
  Image& scratch(size_t index);
  Image& mask(size_t index);
  Rect window() const { return Rect::FromSize({width_, height_}); }
  Rect region() const { return scissorEnabled_ ? scissor_ : window(); }
  Image* clip() { return maskEnabled_ ? &mask(activeMask_) : nullptr; }
  State meshState(Program program, Image* image = nullptr);
  void drawGeometry(const Geometry& geometry, Rml::Vector2f translation, const State& state);
  Geometry* featherVariant(Geometry& geometry);
  bool upload(Geometry& geometry, Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int> indices);
  void freeRange(Geometry& geometry);
  Rml::TextureHandle keepTexture(ImagePtr image, uint64_t bytes);
  void clearInside(Image& target, const Rect& part);
  void blit(Image& target, const Rect& at, Image& source, Rml::Vector2f sourceMin, Rml::Vector2f sourceMax, const Rect& bounds,
            Program program, Blend blend, BlitConstants& values, Image* second = nullptr, Image* clip = nullptr);
  size_t runFilters(Image& source, const Rect& region, Rml::Span<const Rml::CompiledFilterHandle> filters);
  void blur(Image& image, const Rect& region, float sigma);
  bool prepareVideo(Shader& shader, State& state);

  Image* frame_ = nullptr;        // layer zero
  std::vector<ImagePtr> layers_;  // [0] unused
  std::vector<ImagePtr> scratch_; // filter ping-pong
  std::vector<ImagePtr> masks_;   // clip coverage, two because intersecting reads the old one
  ImagePtr blendMask_;
  ImagePtr black_; // one pixel, for a video without a picture
  size_t layerCount_ = 0, activeMask_ = 0;
  Rect maskBounds_; // outside of it the mask holds maskOutside_
  bool maskOutside_ = false;
  int targetWidth_ = 0, targetHeight_ = 0;

  std::vector<std::unique_ptr<Chunk>> chunks_;
  std::vector<Shader*> videoShaders_;
  uint64_t textureBytes_ = 0;

  Rml::Matrix4f projection_, transform_;
  bool rotated_ = false;
  Rect scissor_;
  bool scissorEnabled_ = false, maskEnabled_ = false;
};

} // namespace shard::ui

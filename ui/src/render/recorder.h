// Records RmlUi's draw calls for one frame and replays them into a graphics
// backend only if the frame differs from the previous one. RmlUi has no notion
// of a damaged region: without this, moving the mouse over a static page would
// redraw and present it on every event.
#pragma once

#include <RmlUi/Core/RenderInterface.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace shard::ui {

// A backend is a plain RmlUi render interface that can also tell whether a
// shader's picture changed without its handle changing (video).
class RenderBackend : public Rml::RenderInterface {
public:
  virtual uint64_t shaderContentVersion(Rml::CompiledShaderHandle) const { return 0; }
  // RmlUi frees the vertices of this geometry now, but it will be drawn once
  // more: the release only comes after the frame.
  virtual void keepVertices(Rml::CompiledGeometryHandle) {}
};

class FrameRecorder final : public Rml::RenderInterface {
public:
  // What one window showed last.
  struct History {
    uint64_t hash = 0;
    uint32_t count = 0;
    bool valid = false; // false: the next frame counts as changed (new surface, new device)
  };

  explicit FrameRecorder(RenderBackend& backend) : backend_(backend) {}
  ~FrameRecorder() override;

  void begin(History& window);
  // True if the recorded frame must be drawn: it differs from the last replayed
  // one, or it creates a texture that later frames use.
  bool changed() const;
  void replay();
  // Drops the recorded commands and runs releases that waited for them.
  void end(bool replayed);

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

private:
  // RmlUi holds pointers to these. The serial never repeats, so a recycled
  // address cannot make two different frames look equal.
  struct Resource {
    uintptr_t handle = 0;
    uint64_t serial = 0;
  };
  enum class Op : uint8_t {
    Geometry, Shader, ScissorOff, Scissor, ClipMask, RenderClipMask, Transform, PushLayer, Composite, PopLayer,
    SaveTexture, SaveMask,
  };
  struct Command {
    Op op;
    uint8_t flag = 0;
    uint32_t index = 0, count = 0; // into transforms_ or filters_
    const Resource* geometry = nullptr;
    const Resource* texture = nullptr;
    Resource* extra = nullptr; // shader, or the resource a save command fills in
    Rml::Vector2f translation;
    int rect[4] = {};
  };
  enum class Kind : uint8_t { Geometry, Texture, Filter, Shader };

  Command& push(Op op);
  void mix(uint64_t value);
  void release(Kind kind, uintptr_t handle);
  void destroy(Kind kind, Resource* resource);
  Resource* wrap(uintptr_t handle);

  RenderBackend& backend_;
  std::vector<Command> commands_;
  std::vector<Rml::Matrix4f> transforms_;
  std::vector<const Resource*> filters_;
  std::vector<std::pair<Kind, Resource*>> released_;
  std::vector<Rml::LayerHandle> layers_;
  History* window_ = nullptr; // while recording
  uint64_t hash_ = 0, serial_ = 0;
  uint32_t savedMasks_ = 0;
  Rml::LayerHandle depth_ = 0;
  bool mustReplay_ = false;
};

} // namespace shard::ui

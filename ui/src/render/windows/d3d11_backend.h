// The graphics operations of GpuBackend on a Direct3D 11 context. Knows nothing
// about windows or swap chains: d3d11_renderer.cpp hands it a target for each
// frame.
#pragma once

#include "render/gpu_backend.h"

#include <d3d11_1.h>
#include <wrl/client.h>

namespace shard::ui {

template <typename T> using ComPtr = Microsoft::WRL::ComPtr<T>;

class D3D11Backend final : public GpuBackend {
public:
  D3D11Backend();
  ~D3D11Backend() override;

  bool attach(ID3D11Device* device, std::string& error);
  // Drops every device object. RmlUi's own handles must have been released.
  void detach();

  void beginFrame(ID3D11Texture2D* target, int width, int height, Rml::Colourb background);
  void endFrame();
  void trimTargets() override;

private:
  struct Surface : Image {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
  };
  struct VertexBuffer : Buffer {
    ComPtr<ID3D11Buffer> buffer;
  };
  struct Pipeline;
  struct VideoSlot;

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
  void forgetVideo() override;

  void apply(const State& state, bool mesh);
  void bindImage(UINT slot, ID3D11ShaderResourceView* view);
  void unbindImages();

  ComPtr<ID3D11Device> device_;
  ComPtr<ID3D11DeviceContext1> context_;
  std::unique_ptr<Pipeline> pipeline_;
  std::vector<std::unique_ptr<VideoSlot>> videoSlots_;
  Surface frame_;

  // What the context has now.
  ID3D11RenderTargetView* target_ = nullptr;
  ID3D11ShaderResourceView* images_[4] = {};
  Rect scissor_;
  Program program_ = Program::Count;
  Blend blend_ = Blend::Count;
  Buffer* vertices_ = nullptr; // null: set up for rectangles
  bool wide_ = false;
};

} // namespace shard::ui

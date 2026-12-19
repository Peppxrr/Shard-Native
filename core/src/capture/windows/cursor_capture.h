// The mouse pointer as a texture, for sources whose image does not contain it.
//
// Ported from OBS Studio 32.2.1 plugins/win-capture/cursor-capture.c,
// GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio contributors.
#pragma once

#include "capture/video_source.h"

#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace shard {

// BGRA8 pixels of a pointer shape, top-down.
struct CursorImage {
  std::vector<uint8_t> pixels;
  uint32_t width = 0, height = 0;
  int32_t hotspotX = 0, hotspotY = 0;
  // Made from an AND/XOR mask, which can invert what is below it; see
  // CursorOverlay::invert.
  bool monochrome = false;
  bool valid() const { return !pixels.empty(); }
};

// Reads a cursor's shape through GDI.
CursorImage readCursorImage(HCURSOR cursor);

// Pixels of a monochrome cursor. `mask` holds the 1-bit AND image followed by
// the XOR image, each `height` rows of `stride` bytes.
std::vector<uint8_t> cursorPixelsFromMask(const uint8_t* mask, uint32_t stride, uint32_t width, uint32_t height);

// Render thread only. The shape is read and uploaded only when the system
// cursor handle changes; a frame with the same pointer costs one GetCursorInfo.
class CursorCapture {
public:
  // Polls the pointer. Positions are virtualised to the calling thread's DPI
  // awareness, so the caller switches it to the target window's first.
  void update(ID3D11Device* device, ID3D11DeviceContext* context);

  // Pointer over an image whose top-left is at screen position `origin` and
  // which is shown `shownWidth` x `shownHeight` large on screen. The result is
  // in pixels of the `width` x `height` image. False when the pointer is
  // hidden or outside.
  bool overlay(POINT origin, uint32_t shownWidth, uint32_t shownHeight, uint32_t width, uint32_t height,
               CursorOverlay& out) const;

  void releaseGpu();

private:
  struct CachedTexture {
    uint32_t width = 0, height = 0;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
  };
  bool upload(ID3D11Device* device, ID3D11DeviceContext* context, const CursorImage& image);

  // Pointer shapes come in very few sizes, so textures are reused by size.
  std::vector<CachedTexture> textures_;
  size_t current_ = 0; // index into textures_, valid while hasShape_
  bool hasShape_ = false;
  bool showing_ = false;
  bool monochrome_ = false;
  HCURSOR cursor_ = nullptr;
  POINT position_ = {};
  int32_t hotspotX_ = 0, hotspotY_ = 0;
};

} // namespace shard

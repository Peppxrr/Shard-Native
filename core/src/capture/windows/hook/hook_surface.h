// One captured image source published by the hook: a shared D3D texture, or a
// shared-memory mapping the hook copies every captured present into.
//
// Derived from OBS Studio 32.2.1 plugins/win-capture/game-capture.c,
// GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio contributors.
#pragma once

#include "capture/windows/hook/hook_handle.h"
#include "capture/windows/hook/hook_objects.h"
#include "capture/windows/hook/hook_protocol.h"
#include "gpu/texture.h"

#include <d3d11_4.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>

namespace shard::hook {

// View format for a surface of this resource format.
//
// The hook shares 8-bit surfaces as TYPELESS. Shard always views them as plain
// UNORM, never UNORM_SRGB: the shader reads the sRGB-encoded values exactly as
// the game wrote them, which is what the compositor expects from
// gpu::ColorSpace::Srgb. (An sRGB swap chain is stripped to its UNORM twin by
// the hook; its bytes are sRGB-encoded too.) Other formats are viewed as they
// are. DXGI_FORMAT_UNKNOWN: not a format the hook produces.
DXGI_FORMAT surfaceViewFormat(DXGI_FORMAT resource);

// Meaning of a surface's values, as OBS decides it: FP16 is scRGB, 10-bit is
// PQ while the target's display is in HDR mode, everything else is sRGB.
gpu::ColorSpace surfaceColorSpace(DXGI_FORMAT view, bool displayHdr);

// 16-bit D3D8/D3D9 back buffers have no reliable D3D11 equivalent; expand one
// image to BGRA8.
bool is16BitFormat(DXGI_FORMAT format);
void expand16BitImage(DXGI_FORMAT format, const uint8_t* source, uint32_t sourcePitch, uint8_t* target,
                      uint32_t targetPitch, uint32_t width, uint32_t height);

class HookSurface {
public:
  enum class OpenResult {
    Ok,
    // The mapping is gone already: the hook restarted and will signal again.
    Retry,
    // The game's texture exists but this device cannot open it, so the game
    // renders on another GPU. Reason in `error`.
    NotShareable,
    Failed, // reason in `error`
  };

  // Opens what `info` (a copy, the game can write to the original at any time)
  // describes. `window` is the window we targeted; the hook names the mapping
  // after the window it latched, which can be another one.
  static OpenResult open(const TargetObjects& objects, const HookInfo& info, HWND window, ID3D11Device* device,
                         std::shared_ptr<HookSurface>& surface, std::string& error);

  // ---- render thread
  // Shared memory: takes the newest image if neither side holds it. Never
  // waits. Returns whether the texture may hold new content.
  bool update(ID3D11DeviceContext* context);
  // False until the first image arrived.
  bool hasContent() const { return hasContent_; }
  ID3D11ShaderResourceView* view() const { return view_.Get(); }

  ID3D11Device* device() const { return device_.Get(); }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  bool flipY() const { return flipY_; }
  bool sharedMemory() const { return static_cast<bool>(memory_); }
  DXGI_FORMAT viewFormat() const { return viewFormat_; }

private:
  OpenResult openTexture(const HookInfo& info, std::string& error);
  OpenResult openMemory(const TargetObjects& objects, const HookInfo& info, std::string& error);
  bool createView(DXGI_FORMAT resourceFormat, std::string& error);

  Microsoft::WRL::ComPtr<ID3D11Device> device_;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> texture_;
  Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view_;
  DXGI_FORMAT viewFormat_ = DXGI_FORMAT_UNKNOWN;
  uint32_t width_ = 0, height_ = 0;
  bool flipY_ = false;
  bool hasContent_ = false;

  // Shared memory only. Owned by the surface so the render thread can finish a
  // copy while the control side is already detaching.
  MappedView memory_;
  UniqueHandle mutexes_[2];
  uint32_t imageOffsets_[2] = {};
  uint32_t sourcePitch_ = 0;
  DXGI_FORMAT sourceFormat_ = DXGI_FORMAT_UNKNOWN;
};

} // namespace shard::hook

// Game Capture through the official signed OBS graphics hook.
// Windows implementation: capture/windows/hook/hook_source_windows.cpp.
// Linux: capture/linux/vkcapture_source.cpp implements the same interface with
// the obs-vkcapture wire protocol.
//
// Protocol and behaviour source: OBS 32.2.1 plugins/win-capture/game-capture.c
// plus everything Shard's old patches/obs-game-capture.patch added. The signed
// DLL/EXE payload is used byte for byte and re-verified (SHA-256 + signer)
// before its first use in the process.
#pragma once

#include "capture/video_source.h"
#include "capture_subject.h"
#include "gpu/device.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace shard {

// Facts for diagnostics (PerfSession.capture.hookApi/hookMode).
struct HookFacts {
  std::string api;  // "d3d11" | "d3d12" | "d3d9" | "opengl" | "vulkan" | "" unknown
  std::string mode; // "shared_texture" | "shared_memory" | "" while not capturing
};

class HookSource : public VideoSource {
public:
  // payloadDir: directory holding graphics-hook{32,64}.dll,
  // inject-helper{32,64}.exe, get-graphics-offsets{32,64}.exe, manifest.json
  // and shard-vulkan{32,64}.json. nullptr when the platform has no hook or the
  // payload failed verification (the reason is logged).
  static std::unique_ptr<HookSource> create(gpu::Device& device, const std::string& payloadDir);

  // ---- control
  // Point at a subject. Keeps an existing hook when it is the same target;
  // otherwise detaches and starts acquiring. An empty subject detaches.
  virtual void setTarget(const CaptureSubject& subject) = 0;
  // Try again now: clears a latched acquisition error, restarts an existing
  // hook, and re-injects only when the target has none.
  virtual void retry() = 0;
  // How to read a 10-bit UNORM surface: PQ while the target display is HDR,
  // sRGB otherwise. Never restarts the hook.
  virtual void setDisplayHdr(bool hdr) = 0;
  // Output frame rate, which bounds how often the hook copies the game's
  // image (twice per output frame at most). 60/1 until it is set. Backends
  // without such a limit ignore it.
  virtual void setOutputFrameRate(uint32_t fpsNum, uint32_t fpsDen) { (void)fpsNum; (void)fpsDen; }

  // ---- any thread
  // Top-level (GA_ROOT) window whose swap chain the hook latched while it is
  // capturing; nullopt otherwise.
  virtual std::optional<uintptr_t> hookedWindow() const = 0;
  virtual HookFacts facts() const = 0;
  // Why the hook does not capture this pid ("" when unknown). Linux:
  // "vkcapture_not_enabled".
  virtual std::string unavailableReason(uint32_t pid) const = 0;
  // The reason for a game that shares only textures of another GPU. It is final
  // for that process, and every further attempt would interrupt the game.
  static constexpr char kOtherGpu[] = "hook_other_gpu";
};

} // namespace shard

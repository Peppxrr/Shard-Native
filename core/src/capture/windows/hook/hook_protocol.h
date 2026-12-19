// Wire protocol between this client and OBS's graphics-hook DLL: the names of
// the kernel objects the hook creates in its process and the shared structures
// behind them.
//
// Ported from OBS Studio 32.2.1 shared/obs-hook-config/graphics-hook-info.h and
// graphics-hook-ver.h, GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS
// Studio contributors. The layout is the ABI of the signed payload: never
// change it without changing the payload.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace shard::hook {

// Version of the protocol this client speaks. A DLL already in the target may
// be another capture app's; a higher major means a layout we do not know.
inline constexpr uint32_t kHookVersionMajor = 1;
inline constexpr uint32_t kHookVersionMinor = 8;

// Every name is followed by the target's process id.
inline constexpr wchar_t kEventRestart[] = L"CaptureHook_Restart";      // client -> hook: (re)start capturing
inline constexpr wchar_t kEventStop[] = L"CaptureHook_Stop";            // client -> hook: free the capture
inline constexpr wchar_t kEventReady[] = L"CaptureHook_HookReady";      // hook -> client: new surface published
inline constexpr wchar_t kEventInit[] = L"CaptureHook_Initialize";      // client -> hook: HookInfo is filled in
inline constexpr wchar_t kMutexKeepalive[] = L"CaptureHook_KeepAlive";  // exists while a client is attached
inline constexpr wchar_t kMutexTexture1[] = L"CaptureHook_TextureMutex1";
inline constexpr wchar_t kMutexTexture2[] = L"CaptureHook_TextureMutex2";
inline constexpr wchar_t kMapHookInfo[] = L"CaptureHook_HookInfo";
inline constexpr wchar_t kMapTexture[] = L"CaptureHook_Texture"; // _<root window>_<map id>
inline constexpr wchar_t kPipeName[] = L"CaptureHook_Pipe";      // the hook's log lines

inline std::wstring objectName(const wchar_t* base, uint32_t pid) { return base + std::to_wstring(pid); }

inline std::wstring pipePath(uint32_t pid) { return L"\\\\.\\pipe\\" + objectName(kPipeName, pid); }

// The hook names each surface mapping after the top-level window that owns the
// swap chain and a counter it increments every time it starts capturing.
inline std::wstring textureMapName(uint64_t rootWindow, uint32_t mapId)
{
  return std::wstring(kMapTexture) + L"_" + std::to_wstring(rootWindow) + L"_" + std::to_wstring(mapId);
}

#pragma pack(push, 8)

// Code offsets of the functions to detour, relative to their system DLL. They
// depend on the Windows build, so the get-graphics-offsets helpers measure them.
struct GraphicsOffsets {
  struct {
    uint32_t present;
  } d3d8;
  struct {
    uint32_t present;
    uint32_t presentEx;
    uint32_t presentSwap;
    uint32_t d3d9ClassOffset;     // d3d9_clsoff
    uint32_t isD3d9exClassOffset; // is_d3d9ex_clsoff
  } d3d9;
  struct {
    uint32_t present;
    uint32_t resize;
    uint32_t present1;
  } dxgi;
  uint32_t ddraw[8]; // unused by the hook
  struct {
    uint32_t release;
  } dxgi2;
  struct {
    uint32_t executeCommandLists;
  } d3d12;
};

enum class CaptureType : uint32_t { Memory = 0, Texture = 1 };

struct HookInfo {
  // Written by the hook.
  uint32_t versionMajor;
  uint32_t versionMinor;
  CaptureType type;
  uint32_t window; // HWND of the swap chain, truncated
  uint32_t format; // DXGI_FORMAT (a VkFormat when Vulkan shares a texture)
  uint32_t cx;
  uint32_t cy;
  uint32_t unusedBaseCx;
  uint32_t unusedBaseCy;
  uint32_t pitch; // shared memory only
  uint32_t mapId;
  uint32_t mapSize;
  uint8_t flip; // bottom-up image (OpenGL)

  // Written by the client before kEventInit.
  uint64_t frameInterval; // ns, 0 = every present
  uint8_t unusedUseScale;
  uint8_t forceShmem;
  uint8_t captureOverlay;
  uint8_t allowSrgbAlias; // share 8-bit surfaces as TYPELESS
  GraphicsOffsets offsets;

  uint32_t reserved[126];
};

// Header of a shared-memory capture mapping; two images follow.
struct SharedMemoryHeader {
  int32_t lastTexture; // 0 or 1; -1 until the first image
  uint32_t texture1Offset;
  uint32_t texture2Offset;
};

// Body of a shared-texture capture mapping.
struct SharedTextureHeader {
  uint32_t textureHandle; // legacy (non-NT) D3D shared handle
};

#pragma pack(pop)

static_assert(sizeof(GraphicsOffsets) == 76);
static_assert(sizeof(HookInfo) == 648, "ABI of the signed graphics-hook payload");
static_assert(offsetof(HookInfo, type) == 8);
static_assert(offsetof(HookInfo, window) == 12);
static_assert(offsetof(HookInfo, pitch) == 36);
static_assert(offsetof(HookInfo, mapId) == 40);
static_assert(offsetof(HookInfo, mapSize) == 44);
static_assert(offsetof(HookInfo, flip) == 48);
static_assert(offsetof(HookInfo, frameInterval) == 56);
static_assert(offsetof(HookInfo, forceShmem) == 65);
static_assert(offsetof(HookInfo, captureOverlay) == 66);
static_assert(offsetof(HookInfo, allowSrgbAlias) == 67);
static_assert(offsetof(HookInfo, offsets) == 68);
static_assert(offsetof(HookInfo, reserved) == 144);
static_assert(sizeof(SharedMemoryHeader) == 12);
static_assert(sizeof(SharedTextureHeader) == 4);

// Minimum time between two captured presents. The hook would otherwise copy
// every present of a game running at hundreds of FPS. Half the output frame
// time keeps a fresh image available for every output frame without a fixed
// phase between the two clocks (OBS: limit_framerate off).
constexpr uint64_t captureIntervalNs(uint32_t fpsNum, uint32_t fpsDen)
{
  return fpsNum ? uint64_t{1'000'000'000} * fpsDen / fpsNum / 2 : 0;
}

} // namespace shard::hook

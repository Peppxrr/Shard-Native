// Replay sizing policy, ported from app/src/shared/replay-policy.ts.
#pragma once

#include "shard/contract/settings.h"

#include <cstdint>
#include <optional>

namespace shard::policy {

inline constexpr double kMaxCaptureSeconds = 2147483647.0;
inline constexpr double kMinMemoryMb = 256.0;
inline constexpr double kDecodePrerollSeconds = 2.0;
// Audio sources that get a track of their own (the core's kMaxAudioRows).
inline constexpr int kMaxAudioSources = 10;

// Minimum history implied by save_clip hotkeys (at least 30 s).
double replayHotkeyMinimum(const contract::Settings& settings);

// Encoded-size estimate: matches EncoderManager::effectiveBitrateKbps and the
// ring's audio tracks (master and one per source) at 160 kbps each, with
// 20% headroom and the two-second decode preroll.
double replayMbPerSecond(const contract::Settings& settings);
double replayMemoryMb(const contract::Settings& settings, double seconds);

// One policy for live drafts, persisted settings and the payload sent to
// core. Editing memory changes duration; editing duration changes memory.
contract::Settings reconcileReplaySettings(const contract::Settings& next,
                                           const std::optional<contract::Settings>& previous);

} // namespace shard::policy

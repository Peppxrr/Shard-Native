// Addresses of the Present functions to detour, measured on this Windows build
// by the get-graphics-offsets{32,64}.exe helpers.
//
// A game must not be given zeros instead: the hook then marks Direct3D as done
// and never looks again, so that game process can no longer be captured.
#pragma once

#include "capture/windows/hook/hook_policy.h"
#include "capture/windows/hook/hook_protocol.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <string>

namespace shard::hook {

// The helpers' INI output; nullopt when it has no recognised key.
std::optional<GraphicsOffsets> parseGraphicsOffsets(const std::string& text);

// Whether the hook will detour both Direct3D 9 and DXGI with these.
bool offsetsComplete(const GraphicsOffsets& offsets);

// Runs one helper, if it is the program this build was made with. nullopt with
// the reason in `error`. Blocks for as long as creating D3D8/9/10 devices takes
// (a few hundred milliseconds, bounded).
std::optional<GraphicsOffsets> measureGraphicsOffsets(const std::filesystem::path& helper, const std::string& sha256,
                                                      std::string& error);

// SHA-256 of the helper built for this binary; "" when it was not built.
std::string offsetsHelperSha256(bool is64Bit);

struct OffsetsStatus {
  enum class State { Measuring, Ready, Unavailable } state = State::Unavailable;
  GraphicsOffsets offsets = {};
};

// The offsets of one architecture, measured in the background. A failed
// measurement is repeated when somebody asks, at growing intervals.
class MeasuredOffsets {
public:
  using Measure = std::function<std::optional<GraphicsOffsets>(std::string& error)>;

  MeasuredOffsets(std::string name, Measure measure) : name_(std::move(name)), measure_(std::move(measure)) {}
  // Never waits.
  OffsetsStatus get(int64_t nowMs);

private:
  struct Result {
    std::optional<GraphicsOffsets> offsets;
    std::string error;
  };
  const std::string name_;
  const Measure measure_;
  std::mutex mutex_;
  OffsetsRetry retry_;
  std::optional<GraphicsOffsets> offsets_; // what is used; final
  std::future<Result> running_;
};

// The offsets measured by the helpers in this directory, shared by the process.
// The first call starts measuring.
OffsetsStatus graphicsOffsets(const std::filesystem::path& payloadDirectory, bool is64Bit, int64_t nowMs);

} // namespace shard::hook

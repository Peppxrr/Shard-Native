// What obs-vkcapture's game-side libraries say over their socket and what the
// capturing side answers. Layout and meaning follow src/capture.h,
// src/capture.c and src/vkcapture.c of obs-vkcapture 1.5.6 (Copyright (C) 2021
// David Rosca, GPL-2.0-or-later). No OS calls, so the tests run everywhere.
#pragma once

#include "gpu/linux/dma_buf.h"
#include "gpu/texture.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace shard::capture::vkcapture {

// Abstract stream socket: the name follows a NUL byte and has none at its end.
// Only one program can own it, OBS with its own plugin included.
inline constexpr char kSocketName[] = "/com/obsproject/vkcapture";

inline constexpr size_t kMessageSize = 128; // game to Shard
inline constexpr size_t kControlSize = 32;  // Shard to game

// First message of a connection: the program's name, cut to 47 characters.
struct Hello {
  std::string exe;
};
// The one picture the game draws every frame into. The file descriptors travel
// next to the message; the receiver fills them in.
struct Texture {
  gpu::DmaBufImage image;
  gpu::ColorSpace colorSpace = gpu::ColorSpace::Srgb;
  bool flipY = false;
};
// monostate: not the protocol, or a picture nobody can use. Hang up.
using Message = std::variant<std::monostate, Hello, Texture>;
Message parseMessage(std::span<const uint8_t, kMessageSize> bytes, size_t fileDescriptors);

// How the game shares its picture. A driver that cannot take one way gets the
// next, down to a copy through system memory.
enum class Transfer { Modifiers, NoModifiers, Linear, SystemMemory };

using DeviceUuid = std::array<uint8_t, 16>;
std::array<uint8_t, kControlSize> encodeControl(bool capturing, Transfer transfer, const DeviceUuid& device);

// The conversation with the game Shard captures from.
class Exchange {
public:
  void start(int64_t nowMs);
  Transfer transfer() const { return transfer_; }
  void textureArrived() { waitingSinceMs_ = 0; }
  // The picture cannot be read. False when no other way is left; otherwise send
  // the control message again.
  bool textureUnusable(int64_t nowMs);
  // The game was asked for a picture and never answered.
  bool timedOut(int64_t nowMs) const;

private:
  Transfer transfer_ = Transfer::Modifiers;
  int64_t waitingSinceMs_ = 0;
};

struct Client {
  uint64_t id = 0; // counts up, so the highest is the newest
  uint32_t pid = 0;
  std::string exe;
};
// The connection of a game: the same process, else the same program name
// (launchers hand over to children Shard may know by another pid). The newest
// wins, because games reconnect after they recreated their device. Null when
// there is none.
const Client* findClient(const std::vector<Client>& clients, uint32_t pid, const std::string& exe);

} // namespace shard::capture::vkcapture

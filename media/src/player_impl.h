// Player construction with a substitute audio device, for tests.
#pragma once

#include "audio_output.h"

#include "shard/media/player.h"

#include <functional>
#include <memory>

namespace shard::media {

using AudioOutputFactory = std::function<std::unique_ptr<AudioOutput>(AudioOutputEvents)>;

std::unique_ptr<Player> createPlayer(const GpuContext& gpu, AudioOutputFactory outputs);

} // namespace shard::media

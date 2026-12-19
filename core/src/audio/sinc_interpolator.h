// Reads a stereo stream at fractional positions.
//
// A 32-tap Kaiser-windowed sinc with its cutoff at Nyquist, evaluated from 512
// tabulated phases with linear interpolation between them. Two properties
// matter here: at a whole-sample position the filter is exactly the identity,
// so an uncorrected stream passes through bit-exact, and the output is a
// continuous function of position, so changing the read speed cannot click.
// Meant for speeds within a fraction of a percent of 1; real sample-rate
// conversion (44.1 kHz devices) is done by libswresample before this.
#pragma once

#include <cstddef>
#include <cstdint>

namespace shard::audio {

class SincInterpolator {
public:
  static constexpr int kTaps = 32;
  // Frames needed before and after the read position.
  static constexpr int kHalf = kTaps / 2;

  // Writes `frames` stereo frames to `out`, reading `ring` (interleaved stereo,
  // `mask + 1` frames, followed by a copy of its first kTaps frames) at
  // position, position + step, ...
  static void read(const float* ring, uint64_t mask, double position, double step, float* out, size_t frames);
};

} // namespace shard::audio

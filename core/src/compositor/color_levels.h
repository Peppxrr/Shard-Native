// HDR to SDR levels of Shard's fixed Rec.709 canvas. OBS Studio's defaults
// (Settings > Advanced), so HDR games look the same as in the old app.
#pragma once

namespace shard {

constexpr float kSdrWhiteLevelNits = 300.0f;
constexpr float kScrgbUnitNits = 80.0f;    // scRGB 1.0
constexpr float kPqPeakNits = 10000.0f;    // SMPTE 2084 code value 1.0

// Factors that bring linear source light to "1.0 = SDR white" before
// tonemapping.
constexpr float kScrgbToCanvas = kScrgbUnitNits / kSdrWhiteLevelNits;
constexpr float kPqToCanvas = kPqPeakNits / kSdrWhiteLevelNits;

} // namespace shard

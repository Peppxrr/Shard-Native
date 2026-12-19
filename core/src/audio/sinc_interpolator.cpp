#include "audio/sinc_interpolator.h"

#include <cmath>
#include <memory>
#include <numbers>

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#define SHARD_AUDIO_SSE2 1
#endif

namespace shard::audio {

namespace {

constexpr int kPhases = 512;

double besselI0(double x)
{
  double sum = 1, term = 1;
  for (int k = 1; k < 64 && term > 1e-18 * sum; k++) {
    term *= (x / (2 * k)) * (x / (2 * k));
    sum += term;
  }
  return sum;
}

struct Table {
  // One extra row, so interpolating between phases needs no wrap.
  alignas(16) float taps[kPhases + 1][SincInterpolator::kTaps];

  Table()
  {
    constexpr double kBeta = 9.0;
    constexpr double kHalf = SincInterpolator::kHalf;
    for (int phase = 0; phase <= kPhases; phase++) {
      const double fraction = static_cast<double>(phase) / kPhases;
      double row[SincInterpolator::kTaps];
      double sum = 0;
      for (int tap = 0; tap < SincInterpolator::kTaps; tap++) {
        // Distance from the read position to this input frame.
        const double x = tap - (kHalf - 1) - fraction;
        const double r = x / kHalf;
        const double window = std::abs(r) >= 1 ? 0 : besselI0(kBeta * std::sqrt(1 - r * r)) / besselI0(kBeta);
        const double nearest = std::round(x);
        double sinc;
        if (std::abs(x - nearest) < 1e-12)
          sinc = nearest == 0 ? 1 : 0; // exact identity at whole positions
        else
          sinc = std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
        row[tap] = sinc * window;
        sum += row[tap];
      }
      for (int tap = 0; tap < SincInterpolator::kTaps; tap++)
        taps[phase][tap] = static_cast<float>(row[tap] / sum);
    }
  }
};

const Table& table()
{
  static const std::unique_ptr<const Table> instance = std::make_unique<const Table>();
  return *instance;
}

} // namespace

void SincInterpolator::read(const float* ring, uint64_t mask, double position, double step, float* out, size_t frames)
{
  const Table& filter = table();
  const double base = std::floor(position);
  const auto baseIndex = static_cast<uint64_t>(base);
  const double baseFraction = position - base;
  for (size_t i = 0; i < frames; i++) {
    const double at = baseFraction + static_cast<double>(i) * step;
    const auto whole = static_cast<uint64_t>(at);
    const double phase = (at - static_cast<double>(whole)) * kPhases;
    const int row = static_cast<int>(phase);
    const float blend = static_cast<float>(phase - row);
    const float* a = filter.taps[row];
    const float* b = filter.taps[row + 1];
    const float* in = ring + ((baseIndex + whole - (kHalf - 1)) & mask) * 2;
#ifdef SHARD_AUDIO_SSE2
    const __m128 t = _mm_set1_ps(blend);
    __m128 sum = _mm_setzero_ps();
    for (int tap = 0; tap < kTaps; tap += 4) {
      const __m128 lo = _mm_load_ps(a + tap);
      const __m128 c = _mm_add_ps(lo, _mm_mul_ps(t, _mm_sub_ps(_mm_load_ps(b + tap), lo)));
      sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(in + tap * 2), _mm_unpacklo_ps(c, c)));
      sum = _mm_add_ps(sum, _mm_mul_ps(_mm_loadu_ps(in + tap * 2 + 4), _mm_unpackhi_ps(c, c)));
    }
    _mm_storel_pi(reinterpret_cast<__m64*>(out + i * 2), _mm_add_ps(sum, _mm_movehl_ps(sum, sum)));
#else
    float left = 0, right = 0;
    for (int tap = 0; tap < kTaps; tap++) {
      const float c = a[tap] + blend * (b[tap] - a[tap]);
      left += in[tap * 2] * c;
      right += in[tap * 2 + 1] * c;
    }
    out[i * 2] = left;
    out[i * 2 + 1] = right;
#endif
  }
}

} // namespace shard::audio

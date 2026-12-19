// Shared by the audio tests: checks, tone analysis and synthetic signals.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <numbers>

inline int g_checks = 0;
inline int g_failures = 0;

#define CHECK(cond)                                                                                       \
  do {                                                                                                    \
    g_checks++;                                                                                           \
    if (!(cond)) {                                                                                        \
      g_failures++;                                                                                       \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                         \
    }                                                                                                     \
  } while (0)

// Like CHECK, and prints the measured value with the result.
#define CHECK_VALUE(value, cond)                                                                          \
  do {                                                                                                    \
    g_checks++;                                                                                           \
    if (!(cond)) {                                                                                        \
      g_failures++;                                                                                       \
      std::printf("FAIL %s:%d: %s (%s = %g)\n", __FILE__, __LINE__, #cond, #value,                        \
                  static_cast<double>(value));                                                            \
    }                                                                                                     \
  } while (0)

inline int testResult(const char* name)
{
  std::printf("%s: %d checks, %d failures\n", name, g_checks, g_failures);
  return g_failures ? 1 : 0;
}

// Amplitude of one frequency in one channel of interleaved stereo (Goertzel
// with a Hann window, so other tones do not leak into the result).
inline double toneAmplitude(const float* stereo, size_t frames, double frequency, int channel = 0)
{
  if (frames < 2)
    return 0;
  const double w = 2 * std::numbers::pi * frequency / 48000;
  const double coefficient = 2 * std::cos(w);
  double s1 = 0, s2 = 0, gain = 0;
  for (size_t i = 0; i < frames; i++) {
    const double window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(frames - 1));
    const double s0 = stereo[i * 2 + static_cast<size_t>(channel)] * window + coefficient * s1 - s2;
    s2 = s1;
    s1 = s0;
    gain += window;
  }
  const double power = s1 * s1 + s2 * s2 - coefficient * s1 * s2;
  return 2 * std::sqrt(std::max(power, 0.0)) / gain;
}

inline double decibels(double amplitude)
{
  return 20 * std::log10(std::max(amplitude, 1e-9));
}

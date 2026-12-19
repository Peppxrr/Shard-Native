// Sample pictures for fake_services.cpp.
#include "services/fake_services.h"

#include <algorithm>
#include <cmath>

namespace shard::ui::services {

namespace {

double mix(double a, double b, double t)
{
  return a + (b - a) * t;
}

uint8_t channel(double value)
{
  return static_cast<uint8_t>(std::clamp(value, 0.0, 255.0));
}

struct Rgb {
  double r, g, b;
};

// Top and bottom of the sky; the ridges take their hue from it.
constexpr Rgb kSkies[][2] = {
    {{28, 42, 78}, {222, 140, 96}},    {{16, 30, 44}, {92, 160, 170}},  {{52, 30, 72}, {230, 120, 130}},
    {{70, 110, 160}, {214, 226, 226}}, {{20, 22, 34}, {96, 104, 160}},  {{90, 60, 44}, {240, 196, 120}},
    {{18, 48, 40}, {150, 190, 120}},
};

} // namespace

uint32_t fakeHash(uint32_t value)
{
  value ^= value >> 16;
  value *= 0x7feb352dU;
  value ^= value >> 15;
  value *= 0x846ca68bU;
  return value ^ (value >> 16);
}

double fakeNoise(uint32_t seed, double x)
{
  const double cell = std::floor(x);
  const double t = x - cell;
  const auto at = [&](double c) {
    return fakeHash(seed + static_cast<uint32_t>(static_cast<int64_t>(c) * 7919)) / 4294967295.0;
  };
  return mix(at(cell), at(cell + 1), t * t * (3 - 2 * t));
}

media::Image fakeIcon(uint32_t rgb)
{
  constexpr int kSize = 64;
  media::Image image{kSize, kSize, std::vector<uint8_t>(kSize * kSize * 4)};
  for (int y = 0; y < kSize; ++y)
    for (int x = 0; x < kSize; ++x) {
      uint8_t* p = image.bgra.data() + (y * kSize + x) * 4;
      const double dx = std::max({10.0 - x, x - 53.0, 0.0});
      const double dy = std::max({10.0 - y, y - 53.0, 0.0});
      const double inside = std::clamp(10.5 - std::hypot(dx, dy), 0.0, 1.0);
      const double mark = std::clamp(15.0 - (std::abs(x - 31.5) + std::abs(y - 31.5)), 0.0, 1.0);
      for (int c = 0; c < 3; ++c)
        p[c] = channel(mix((rgb >> (8 * c)) & 0xff, 245, mark));
      p[3] = channel(inside * 255);
    }
  return image;
}

media::Image fakeFrame(uint32_t seed, double time, int width, int height)
{
  media::Image image;
  image.width = std::max(1, width);
  image.height = std::max(1, height);
  image.bgra.resize(static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4);

  const auto& sky = kSkies[fakeHash(seed) % std::size(kSkies)];
  const double sunX = 0.2 + 0.6 * (fakeHash(seed + 1) % 1000) / 1000.0;
  const double sunY = 0.25 + 0.2 * (fakeHash(seed + 2) % 1000) / 1000.0;
  const double aspect = static_cast<double>(image.width) / image.height;
  for (int x = 0; x < image.width; ++x) {
    const double u = static_cast<double>(x) / image.width;
    double ridges[3];
    for (int layer = 0; layer < 3; ++layer) {
      const double at = u * (3 + layer * 2.5) + time * (0.05 + layer * 0.12);
      const uint32_t key = seed * 31 + static_cast<uint32_t>(layer) * 1009;
      ridges[layer] = 0.48 + layer * 0.16 - 0.22 * fakeNoise(key, at) - 0.05 * fakeNoise(key + 3, at * 5);
    }
    for (int y = 0; y < image.height; ++y) {
      const double v = static_cast<double>(y) / image.height;
      Rgb color{mix(sky[0].r, sky[1].r, v * 1.4), mix(sky[0].g, sky[1].g, v * 1.4), mix(sky[0].b, sky[1].b, v * 1.4)};
      const double distance = std::hypot((u - sunX) * aspect, v - sunY);
      const double glow = std::clamp(1.0 - distance / 0.5, 0.0, 1.0);
      const double disc = std::clamp((0.07 - distance) * image.height, 0.0, 1.0);
      const double light = glow * glow * 0.35 + disc * 0.6;
      color = {mix(color.r, 255, light), mix(color.g, 244, light), mix(color.b, 220, light)};
      for (int layer = 0; layer < 3; ++layer)
        if (v > ridges[layer]) {
          const double depth = 0.62 - layer * 0.22 - std::clamp((v - ridges[layer]) * 2.5, 0.0, 1.0) * 0.25;
          color = {mix(sky[0].r * 0.5, sky[1].r, depth) * 0.8, mix(sky[0].g * 0.5, sky[1].g, depth) * 0.8,
                   mix(sky[0].b * 0.5, sky[1].b, depth) * 0.85};
        }
      uint8_t* p = image.bgra.data() + (static_cast<size_t>(y) * image.width + x) * 4;
      p[0] = channel(color.b);
      p[1] = channel(color.g);
      p[2] = channel(color.r);
      p[3] = 255;
    }
  }
  return image;
}

} // namespace shard::ui::services

// CSS colours as numbers. RCSS knows fewer notations and reads the alpha of
// rgba() differently, so everything leaves here as #rrggbb or #rrggbbaa.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace shard::ui::themes::css {

struct Color {
  double r = 0, g = 0, b = 0, a = 1; // 0 to 1, sRGB, alpha not multiplied in
};

// Names, #hex, rgb(), hsl(), hwb(), oklab(), oklch() and color-mix(). `text`
// must not contain var() any more.
std::optional<Color> parseColor(std::string_view text);
bool isColorFunction(std::string_view name);
std::string toHex(const Color& color);

} // namespace shard::ui::themes::css

// The small popover behind a colour option of a theme.
#pragma once

#include "runtime/view.h"

#include <functional>
#include <optional>
#include <string>

namespace shard::ui::app::settings {

struct Hsv {
  double hue = 0;        // 0..360
  double saturation = 0; // 0..1
  double value = 0;      // 0..1
};
// "#85dcc4", with or without the number sign, or "#8dc".
std::optional<std::string> parseHex(const std::string& text);
Hsv toHsv(const std::string& hex);
std::string toHex(const Hsv& color);

// `changed` gets every colour on the way.
void openColorPicker(Rml::Element* button, const std::string& hex, std::function<void(const std::string& hex)> changed);

} // namespace shard::ui::app::settings

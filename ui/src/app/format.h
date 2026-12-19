// Texts several pages show. Everything here follows "Writing" in
// docs/UI-DESIGN.md.
#pragma once

#include "shard/contract/settings.h"

#include <string>
#include <vector>

namespace shard::ui::app {

std::string clock(double seconds);        // 0:07, 12:41, 1:02:33
// The clip lengths the app offers.
inline constexpr double kClipLengths[] = {30, 60, 120, 300};
std::string lastSeconds(double seconds);  // "last 30s", "last 2m"
std::string bytesShort(double bytes);     // "12.4 GB"
std::string encoderLabel(const std::string& id);                  // "NVENC H.264"
std::string qualityLabel(const contract::VideoSettings& video);   // "Medium, 8 Mbps"
std::vector<std::string> acceleratorParts(const std::string& accelerator); // Ctrl, Shift, F8
std::string escapeRml(const std::string& text);

} // namespace shard::ui::app

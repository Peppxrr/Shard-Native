// The few image operations the services need themselves: PNG output for icon
// caches and samples, and scaling for drag images.
#pragma once

#include "shard/media/previews.h"

#include <string>
#include <vector>

namespace shard::ui::services {

// `bgra` is straight (not premultiplied) alpha.
std::vector<uint8_t> encodePng(const media::Image& image);
bool writePng(const media::Image& image, const std::string& path, std::string& error);

// Area-averaged; never enlarges.
media::Image scaleToFit(const media::Image& image, int maxWidth, int maxHeight);

} // namespace shard::ui::services

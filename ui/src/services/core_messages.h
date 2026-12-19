// What the core reports, in words for the user. The one place that maps codes
// and names from the core to text.
#pragma once

#include <string>

namespace shard::ui::services {

struct CoreErrorText {
  std::string text;   // what happened and what helps
  std::string detail; // the core's own words when they say more, else empty
  bool storage = false; // the drive or folder is the problem
};

// For "error" events: {code, message}. Unknown codes keep the core's message.
CoreErrorText describeCoreError(const std::string& code, const std::string& message);

// Why there is no picture, for the reason of a "capture.method" event. Empty
// text when there is one, or when only the first frame is missing.
CoreErrorText describeMissingPicture(const std::string& reason);

// "Game capture", "Window capture", ... Empty for "none" and unknown names.
std::string captureMethodLabel(const std::string& method);

} // namespace shard::ui::services

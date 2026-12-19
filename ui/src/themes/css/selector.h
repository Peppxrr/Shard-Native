// Maps selectors of Theme API 1 to the elements of this app: same meaning, other
// element names. docs/THEME-API.md lists what themes may use.
#pragma once

#include "themes/css/work.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace shard::ui::themes::css {

// Elements on which only some properties work.
enum class Part {
  Normal,
  Window,   // the app decides where it is and how large
  Timeline, // drawn by the timeline, which takes colours and borders from it
};

struct Selector {
  std::string rcss;
  // "body" with nothing but attributes, such as [data-theme-compact="true"].
  bool root = false;
  std::map<std::string, std::string> rootAttributes; // "*" means any value
  int specificity = 0;
  Part part = Part::Normal;
  // For a page: what floats above it. Its variables have to be set there too,
  // because menus and dialogs are not inside of the page here.
  std::string floating;
  std::string error; // not empty: cannot be used, and why
};

// One comma separated part can become several selectors. Throws TooMuchWork.
std::vector<Selector> mapSelectors(std::string_view css, Work* work = nullptr);

// The app's icon file for an icon name of Theme API 1. Empty for the names the
// app has no use for.
std::string iconFile(std::string_view name);
// Another file that stands where the old app had this one, empty without.
std::string iconVariant(std::string_view file);

// Conditions of @media, of which any may hold; "" always does. Throws
// Unsupported. `matches` is false if it can never hold here.
std::vector<std::string> mapMedia(std::string_view css, bool& matches);

} // namespace shard::ui::themes::css

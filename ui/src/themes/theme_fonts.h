// Fonts for themes: files they bring along, and fonts that are installed.
// RmlUi keeps fonts until the app ends, so each is only loaded once. UI thread.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace shard::ui::themes {

struct InstalledFont {
  std::filesystem::path path;
  int face = 0;
  int weight = 400; // what the file holds, or is set to if it holds many
};

// The upright faces of a font family near the weights the app uses. Empty if it
// is not installed.
std::vector<InstalledFont> findInstalledFont(const std::string& family);

// Loads a font file and returns the family name for RCSS; empty if it cannot be
// read. The same file is only kept once.
std::string loadThemeFont(const std::string& bytes, std::string_view style, std::string_view weight);

// The first usable family of a CSS list as a name for RCSS; empty if there is
// none. Generic names such as "monospace" lead to the app's own fonts. `lookups` is
// how many other names may still be looked for, and counts down.
std::string chooseFontFamily(const std::vector<std::string>& names, int& lookups);

} // namespace shard::ui::themes

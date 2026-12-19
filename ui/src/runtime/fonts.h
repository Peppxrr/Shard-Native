#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace shard::ui {

struct SystemFont {
  std::filesystem::path path;
  int face = 0;
};

// Fonts of the system that cover what the bundled ones do not (Cyrillic, Greek,
// CJK, Thai, symbols, emoji), best match for the user's language first.
std::vector<SystemFont> systemFallbackFonts();
// The system's fixed-width font, best first.
std::vector<SystemFont> systemMonoFonts();

// Registers "Inter" (400, 500 and 600) from `folder`, the system's fixed-width
// font as "Shard Mono" and the system's fallback fonts with RmlUi.
// Files are mapped, not read: RmlUi keeps them open for the life of the process
// and a CJK font alone would cost 20 MB. Call once after Rml::Initialise.
void loadFonts(const std::filesystem::path& folder);

} // namespace shard::ui

#include "runtime/fonts.h"

#include "runtime/mapped_file.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Log.h>

namespace shard::ui {

namespace {

bool load(const std::filesystem::path& path, int face, bool fallback, const std::string& family, int weight = 0)
{
  const Rml::Span<const Rml::byte> data = mapFileForever(path);
  return data.data() && Rml::LoadFontFace(data, family, Rml::Style::FontStyle::Normal, static_cast<Rml::Style::FontWeight>(weight), fallback, face);
}

} // namespace

void loadFonts(const std::filesystem::path& folder)
{
  // One variable font file. Naming the weights keeps the others, which nothing
  // uses, out of memory.
  for (const int weight : {400, 500, 600}) {
    load(folder / "Inter.ttf", 0, false, "Inter", weight);
    // The name inside the file, for style sheets that use it.
    load(folder / "Inter.ttf", 0, false, "Inter Variable", weight);
  }
  for (const SystemFont& font : systemMonoFonts())
    if (load(font.path, font.face, false, "Shard Mono", 400))
      break;
  int index = 0;
  for (const SystemFont& font : systemFallbackFonts())
    load(font.path, font.face, true, "shard-fallback-" + std::to_string(index++));
}

} // namespace shard::ui

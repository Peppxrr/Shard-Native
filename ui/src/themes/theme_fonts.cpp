#include "themes/theme_fonts.h"

#include "runtime/mapped_file.h"
#include "services/text.h"

#include <RmlUi/Core/Core.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>

namespace shard::ui::themes {

namespace {

bool load(Rml::Span<const Rml::byte> data, const std::string& family, bool italic, int weight, int face)
{
  return data.data() && Rml::LoadFontFace(data, family, italic ? Rml::Style::FontStyle::Italic : Rml::Style::FontStyle::Normal,
                                           static_cast<Rml::Style::FontWeight>(weight), false, face);
}

int parseWeight(std::string_view text, int fallback)
{
  if (text == "bold")
    return 700;
  const int weight = std::atoi(std::string(text).c_str());
  return weight >= 1 && weight <= 1000 ? weight : fallback;
}

} // namespace

std::string loadThemeFont(const std::string& bytes, std::string_view style, std::string_view weight)
{
  struct Loaded {
    std::unique_ptr<std::string> bytes; // RmlUi reads from here as long as it runs
    std::string family;
  };
  static std::map<std::string, Loaded> loaded;

  uint64_t hash = 0xcbf29ce484222325;
  for (const char c : bytes)
    hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3;
  char name[64];
  std::snprintf(name, sizeof(name), "theme-font-%016llx", static_cast<unsigned long long>(hash));
  const std::string key = std::string(name) + " " + std::string(style) + " " + std::string(weight);
  if (const auto it = loaded.find(key); it != loaded.end())
    return it->second.family;

  auto kept = std::make_unique<std::string>(bytes);
  const Rml::Span<const Rml::byte> data(reinterpret_cast<const Rml::byte*>(kept->data()), kept->size());
  const bool italic = style.starts_with("italic") || style.starts_with("oblique");
  // "100 900" is a range: load the weights the app uses from it.
  const size_t space = weight.find(' ');
  const int from = parseWeight(weight.substr(0, space), 400);
  const int to = space == std::string_view::npos ? from : parseWeight(weight.substr(space + 1), from);
  bool any = false;
  for (const int wanted : {400, 500, 600, 700})
    if (from < to && wanted >= from && wanted <= to)
      any = load(data, name, italic, wanted, 0) || any;
  if (!any)
    any = load(data, name, italic, from, 0);
  Loaded entry{any ? std::move(kept) : nullptr, any ? name : ""};
  return loaded.emplace(key, std::move(entry)).first->second.family;
}

std::string chooseFontFamily(const std::vector<std::string>& names, int& lookups)
{
  static std::map<std::string, std::string> installed; // lower case name -> family for RCSS, or empty
  for (const std::string& name : names) {
    const std::string known = services::lowerText(name);
    if (known == "inter" || known == "inter variable" || known == "sans-serif" || known == "serif" || known == "system-ui" || known == "ui-sans-serif")
      return "Inter";
    if (known == "shard mono" || known == "monospace" || known == "ui-monospace")
      return "Shard Mono";
    // Nothing that would mean something else in RCSS.
    if (known.empty() || known.size() > 64 || known.find_first_of("\"'\\;{}()<>/*,:") != std::string::npos)
      continue;
    auto it = installed.find(known);
    if (it == installed.end()) {
      if (lookups <= 0)
        continue;
      --lookups;
      it = installed.try_emplace(known).first;
      for (const InstalledFont& font : findInstalledFont(name))
        if (load(mapFileForever(font.path), name, false, font.weight, font.face))
          it->second = name;
    }
    if (!it->second.empty())
      return it->second;
  }
  return {};
}

} // namespace shard::ui::themes

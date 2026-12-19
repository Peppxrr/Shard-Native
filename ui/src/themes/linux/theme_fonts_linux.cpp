#include "themes/theme_fonts.h"

#include "services/text.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <utility>

namespace shard::ui::themes {

// The command line tool of fontconfig, as for the app's own fonts. It always
// answers with something, so the family has to be compared.
std::vector<InstalledFont> findInstalledFont(const std::string& family)
{
  // The name goes into a shell command.
  const bool plain = std::all_of(family.begin(), family.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '.' || c == '_' || static_cast<unsigned char>(c) >= 0x80;
  });
  std::vector<InstalledFont> fonts;
  if (!plain || family.empty())
    return fonts;
  // fontconfig counts weights in another way: 80 is 400, 200 is 700.
  for (const auto& [weight, theirs] : {std::pair{400, 80}, std::pair{500, 100}, std::pair{600, 180}, std::pair{700, 200}}) {
    const std::string command = "fc-match -f '%{family}\\n%{file}\\n%{index}\\n%{variable}' '" + family + ":slant=0:weight=" + std::to_string(theirs) + "' 2>/dev/null";
    const std::unique_ptr<FILE, int (*)(FILE*)> pipe(::popen(command.c_str(), "r"), &::pclose);
    if (!pipe)
      continue;
    std::string text;
    std::array<char, 512> buffer;
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe.get()))
      text += buffer.data();
    std::istringstream lines(text);
    std::string names, file, index, variable;
    if (!std::getline(lines, names) || !std::getline(lines, file) || !std::getline(lines, index))
      continue;
    std::getline(lines, variable); // one file for every weight
    // "Noto Sans,Noto Sans Medium"
    // If it has another name, the font is not there in any weight. Each question
    // takes a moment, and themes name fonts few people have.
    if (("," + services::lowerText(names) + ",").find("," + services::lowerText(family) + ",") == std::string::npos)
      break;
    if (variable != "True" && std::any_of(fonts.begin(), fonts.end(), [&](const InstalledFont& f) { return f.path == file; }))
      continue;
    fonts.push_back({file, std::atoi(index.c_str()) & 0xffff, weight});
  }
  return fonts;
}

} // namespace shard::ui::themes

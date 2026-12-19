#include "themes/theme_store.h"

#include "services/text.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <system_error>
#include <tuple>

namespace shard::ui::themes {

namespace fs = std::filesystem;
using services::fromPath;
using services::toPath;

namespace {

constexpr uintmax_t kTextLimit = 2u * 1024 * 1024;
constexpr uintmax_t kAssetLimit = 50u * 1024 * 1024;
constexpr size_t kSheetsLimit = 8u * 1024 * 1024; // all of a theme

bool isSheetName(const std::string& name)
{
  const std::string type = services::extension(name);
  return type == "css" || type == "rcss";
}

std::string stem(const std::string& name) { return name.substr(0, name.rfind('.')); }

// "nul", "COM1.css": Windows opens a device for these in any folder.
bool isDeviceName(std::string_view segment)
{
  std::string name = services::lowerText(segment.substr(0, segment.find('.')));
  while (name.ends_with(' '))
    name.pop_back();
  for (const char* device : {"con", "prn", "aux", "nul", "conin$", "conout$", "clock$"})
    if (name == device)
      return true;
  if (!name.starts_with("com") && !name.starts_with("lpt"))
    return false;
  name.erase(0, 3);
  // The small digits 1 to 3 count as well.
  return (name.size() == 1 && name[0] >= '0' && name[0] <= '9') || name == "\xC2\xB9" || name == "\xC2\xB2" || name == "\xC2\xB3";
}

// Both paths with links followed: a link in a theme must not open the rest of
// the disk to it.
fs::path inside(const fs::path& root, const fs::path& file, const std::string& path)
{
  std::error_code ec;
  const fs::path base = fs::canonical(root, ec);
  const fs::path target = ec ? fs::path() : fs::canonical(file, ec);
  if (ec)
    throw std::runtime_error("Cannot open " + path + ".");
  const fs::path relative = target.lexically_relative(base);
  if (relative.empty() || relative == "." || *relative.begin() == "..")
    throw std::runtime_error("Theme path leaves its folder.");
  return target;
}

// The JSON library takes any depth, but copies and deletes it recursively.
template <class Json> Json parseJson(const std::string& text)
{
  return Json::parse(text, [](int depth, typename Json::parse_event_t, Json&) {
    if (depth > 32)
      throw std::runtime_error("theme.json is nested too deep.");
    return true;
  });
}

nlohmann::ordered_json parseManifestText(std::string text)
{
  if (text.starts_with("\xEF\xBB\xBF"))
    text.erase(0, 3);
  try {
    return parseJson<nlohmann::ordered_json>(text);
  } catch (const nlohmann::ordered_json::parse_error& error) {
    const size_t at = std::min(error.byte, text.size());
    const auto line = 1 + std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(at), '\n');
    throw std::runtime_error("theme.json is not valid JSON, see line " + std::to_string(line) + ".");
  }
}

} // namespace

bool isThemePath(std::string_view path)
{
  if (services::sanitizeUtf8(path) != path)
    return false;
  for (size_t at = 0; at <= path.size();) {
    const size_t end = std::min(path.find('/', at), path.size());
    const std::string_view segment = path.substr(at, end - at);
    // Windows ignores dots and spaces at the end, so ".. " is another "..".
    if (segment.empty() || segment.ends_with('.') || segment.ends_with(' ') || isDeviceName(segment))
      return false;
    if (std::any_of(segment.begin(), segment.end(), [](char c) { return c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20; }))
      return false;
    at = end + 1;
  }
  return true;
}

std::string joinThemePath(const std::string& folder, std::string_view relative)
{
  std::string out = folder;
  for (size_t at = 0; at <= relative.size();) {
    const size_t end = std::min(relative.find('/', at), relative.size());
    const std::string_view segment = relative.substr(at, end - at);
    at = end + 1;
    if (segment == "..") {
      if (out.empty())
        return ".."; // out of the Themes folder, which isThemePath() refuses
      out.resize(out.rfind('/') == std::string::npos ? 0 : out.rfind('/'));
    } else if (segment != ".") {
      out += (out.empty() ? "" : "/") + std::string(segment);
    }
  }
  return out;
}

bool isBuiltinTheme(const std::string& id)
{
  return std::find(std::begin(kBuiltinThemeIds), std::end(kBuiltinThemeIds), id) != std::end(kBuiltinThemeIds);
}

nlohmann::json valuesToJson(const ThemeValues& values)
{
  nlohmann::json out = nlohmann::json::object();
  for (const auto& [key, value] : values) {
    switch (value.kind) {
    case ThemeValue::Kind::String: out[key] = value.stringValue; break;
    case ThemeValue::Kind::Number: out[key] = value.numberValue; break;
    case ThemeValue::Kind::Boolean: out[key] = value.boolValue; break;
    }
  }
  return out;
}

ThemeStore::ThemeStore(fs::path dir, std::string appVersion) : dir_(std::move(dir)), appVersion_(std::move(appVersion)) {}

// --- files -------------------------------------------------------------------

fs::path ThemeStore::resolve(const std::string& path) const
{
  if (!isThemePath(path))
    throw std::runtime_error("\"" + services::sanitizeUtf8(path) + "\" is not a path below the Themes folder.");
  return dir_ / toPath(path);
}

std::string ThemeStore::read(const std::string& path, uintmax_t limit, const char* tooLarge) const
{
  const fs::path file = inside(dir_, resolve(path), path);
  std::error_code ec;
  if (!fs::is_regular_file(file, ec))
    throw std::runtime_error(path + " is not a file.");
  if (fs::file_size(file, ec) > limit || ec)
    throw std::runtime_error(tooLarge);
  auto text = services::readTextFile(fromPath(file), limit);
  if (!text)
    throw std::runtime_error("Cannot read " + path + ".");
  return std::move(*text);
}

std::string ThemeStore::readText(const std::string& path) const
{
  return read(path, kTextLimit, "Theme text files must be smaller than 2 MB.");
}

std::string ThemeStore::readAsset(const std::string& path) const
{
  return read(path, kAssetLimit, "Theme resources must be smaller than 50 MB.");
}

bool ThemeStore::exists(const std::string& path) const
{
  std::error_code ec;
  return isThemePath(path) && fs::exists(resolve(path), ec);
}

SheetFile ThemeStore::sheet(const std::string& path) const
{
  if (services::extension(path) == "rcss")
    return {path, true, {}};
  const std::string native = stem(path) + ".rcss";
  return exists(native) ? SheetFile{native, true, {}} : SheetFile{path, false, {}};
}

std::optional<SheetFile> ThemeStore::customSheet() const
{
  const SheetFile found = sheet("custom.css");
  return exists(found.path) ? std::optional(found) : std::nullopt;
}

// --- discovery ---------------------------------------------------------------

std::vector<ThemeStore::Location> ThemeStore::locations() const
{
  std::error_code ec;
  fs::create_directories(dir_, ec);
  std::vector<Location> found;
  for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
    // Windows and Linux both allow names that are not valid Unicode. Those have
    // no path as a theme would write it.
    std::string name;
    try {
      name = fromPath(it->path().filename());
    } catch (const std::system_error&) {
      continue;
    }
    if (services::sanitizeUtf8(name) != name)
      continue;
    // The entry itself, not what a link points to.
    std::error_code unreadable;
    const fs::file_type type = it->symlink_status(unreadable).type();
    if (type == fs::file_type::directory)
      found.push_back({name, shard::themes::sanitizeThemeId(name), false});
    else if (type == fs::file_type::regular && isSheetName(name) && services::lowerText(stem(name)) != "custom")
      found.push_back({name, shard::themes::sanitizeThemeId(stem(name)), true});
  }
  // A folder keeps its identity when a file with the same name is dropped in.
  // After that the exact name wins, then the alphabet. A native sheet comes
  // before a CSS one.
  const auto key = [](const Location& l) {
    const std::string name = services::lowerText(l.file ? stem(l.name) : l.name);
    return std::make_tuple(l.file, name != l.id, name, l.file && services::extension(l.name) != "rcss", l.name);
  };
  std::sort(found.begin(), found.end(), [&](const Location& a, const Location& b) { return key(a) < key(b); });
  return found;
}

ThemeDocument ThemeStore::document(const Location& location) const
{
  ThemeDocument doc;
  if (location.file) {
    doc.sheets = {sheet(location.name)};
    doc.sheets[0].text = readText(doc.sheets[0].path);
    doc.meta = shard::themes::parseThemeMeta(doc.sheets[0].text, stem(location.name));
    return doc;
  }

  doc.folder = location.name;
  const fs::path folder = inside(dir_, resolve(location.name), location.name);
  const std::string prefix = location.name + "/";
  SheetFile main = sheet(prefix + "theme.css");
  const bool hasMain = exists(main.path);
  main.text = hasMain ? readText(main.path) : "";
  doc.meta = shard::themes::parseThemeMeta(main.text, location.name);

  std::vector<std::string> styles = {"theme.css"};
  if (exists(prefix + "theme.json")) {
    const nlohmann::ordered_json ordered = parseManifestText(readText(prefix + "theme.json"));
    const ThemeManifest manifest = shard::themes::parseThemeManifest(nlohmann::json(ordered), appVersion_);
    if (manifest.name)
      doc.meta.name = *manifest.name;
    for (const auto& [from, to] : {std::pair(&manifest.author, &doc.meta.author), std::pair(&manifest.version, &doc.meta.version),
                                   std::pair(&manifest.description, &doc.meta.description)})
      if (*from)
        *to = *from;
    styles = manifest.styles;
    if (const auto settings = ordered.find("settings"); settings != ordered.end())
      for (const auto& [name, option] : settings->items())
        doc.options.emplace_back(name, manifest.settings.at(name));
    const nlohmann::json saved = savedValues();
    const auto mine = saved.find(doc.meta.id);
    doc.values = shard::themes::normalizeThemeValues(manifest.settings, mine == saved.end() ? nlohmann::json() : *mine);
  }
  // Every sheet has to be there before the theme in use is touched.
  size_t total = 0;
  for (const std::string& style : styles) {
    SheetFile file = sheet(joinThemePath(location.name, style));
    inside(folder, resolve(file.path), file.path);
    file.text = hasMain && file.path == main.path ? main.text : readText(file.path);
    total += file.text.size();
    if (total > kSheetsLimit)
      throw std::runtime_error("The style sheets of a theme must be smaller than 8 MB together.");
    doc.sheets.push_back(std::move(file));
  }
  return doc;
}

std::vector<ThemeDocument> ThemeStore::list() const
{
  std::set<std::string> used(std::begin(kBuiltinThemeIds), std::end(kBuiltinThemeIds));
  std::vector<ThemeDocument> out;
  for (const Location& location : locations()) {
    if (!used.insert(location.id).second)
      continue;
    try {
      out.push_back(document(location));
    } catch (const std::exception& error) {
      ThemeDocument broken;
      broken.meta.id = location.id;
      broken.meta.name = location.name;
      broken.meta.error = error.what();
      out.push_back(std::move(broken));
    }
  }
  return out;
}

std::optional<ThemeDocument> ThemeStore::read(const std::string& id) const
{
  const std::string wanted = shard::themes::sanitizeThemeId(id);
  if (isBuiltinTheme(wanted))
    return std::nullopt;
  for (const Location& location : locations())
    if (location.id == wanted)
      return document(location);
  return std::nullopt;
}

// --- option values -----------------------------------------------------------

nlohmann::json ThemeStore::savedValues() const
{
  const auto text = services::readTextFile(fromPath(dir_.parent_path() / "theme-options.json"), kTextLimit);
  try {
    auto json = parseJson<nlohmann::json>(text.value_or(""));
    if (json.is_object())
      return json;
  } catch (const std::exception&) {
    // every option gets its default
  }
  return nlohmann::json::object();
}

ThemeValues ThemeStore::saveValues(const ThemeDocument& theme, const nlohmann::json& values)
{
  // One at a time, or two changes shortly after each other could lose one.
  const std::lock_guard lock(saving_);
  const ThemeValues kept = shard::themes::normalizeThemeValues({theme.options.begin(), theme.options.end()}, values);
  nlohmann::json all = savedValues();
  all[theme.meta.id] = valuesToJson(kept);
  std::string error;
  if (!services::writeFileAtomic(fromPath(dir_.parent_path() / "theme-options.json"), all.dump(2), error))
    throw std::runtime_error(error);
  return kept;
}

} // namespace shard::ui::themes

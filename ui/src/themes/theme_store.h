// Finds themes on disk: folders and single files in <userData>/Themes, with
// their manifest, options and saved option values. No UI, so it can run on a
// worker thread. Errors are exceptions with a text for the user.
#pragma once

#include "shard/themes/theme_validation.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace shard::ui::themes {

using shard::themes::ThemeManifest;
using shard::themes::ThemeMeta;
using shard::themes::ThemeOption;
using shard::themes::ThemeValue;
using shard::themes::ThemeValues;

inline constexpr const char* kBuiltinThemeIds[] = {"default", "oled", "midnight"};
bool isBuiltinTheme(const std::string& id);

// Whether a path, as a theme writes it, can only mean something below the
// Themes folder. Looks at the text alone: asking Windows about a path like
// "//server/share" already connects to that server.
bool isThemePath(std::string_view path);
// `relative` as seen from `folder`, with "." and ".." worked out.
std::string joinThemePath(const std::string& folder, std::string_view relative);

// A style sheet of a theme, as a path below the Themes folder.
struct SheetFile {
  std::string path;    // "My theme/pages/library.css", with forward slashes
  bool native = false; // RCSS, used as it is; otherwise CSS that needs translating
  std::string text;    // in a ThemeDocument only
};

struct ThemeDocument {
  ThemeMeta meta;
  std::string folder; // "" for a single file
  std::vector<SheetFile> sheets;
  std::vector<std::pair<std::string, ThemeOption>> options; // in the manifest's order
  ThemeValues values;
};

class ThemeStore {
public:
  // `dir` is the Themes folder. It is created when themes are looked for.
  ThemeStore(std::filesystem::path dir, std::string appVersion);

  const std::filesystem::path& dir() const { return dir_; }

  // Every custom theme. One that cannot be used has `meta.error` set.
  std::vector<ThemeDocument> list() const;
  // Nothing for built-in and unknown themes. Throws if the theme is broken.
  std::optional<ThemeDocument> read(const std::string& id) const;
  // Themes/custom.rcss or custom.css, the user's own changes to every theme.
  std::optional<SheetFile> customSheet() const;

  // Keeps the values for this theme and returns them as they will be read
  // back: unknown keys dropped, numbers clamped. Any thread may call this.
  ThemeValues saveValues(const ThemeDocument& theme, const nlohmann::json& values);

  // Files below the Themes folder, also after following links. `path` uses
  // forward slashes; one that isThemePath() refuses is never looked for.
  std::string readText(const std::string& path) const;
  std::string readAsset(const std::string& path) const;
  bool exists(const std::string& path) const;

private:
  struct Location {
    std::string name; // file or folder name
    std::string id;
    bool file = false;
  };
  std::vector<Location> locations() const;
  ThemeDocument document(const Location& location) const;
  // A native sheet next to a CSS one takes its place.
  SheetFile sheet(const std::string& path) const;
  // The only way from a path of a theme to one of the system.
  std::filesystem::path resolve(const std::string& path) const;
  std::string read(const std::string& path, uintmax_t limit, const char* tooLarge) const;
  nlohmann::json savedValues() const;

  std::filesystem::path dir_;
  std::string appVersion_;
  std::mutex saving_;
};

// {"accent": "#85dcc4", "compact": true}
nlohmann::json valuesToJson(const ThemeValues& values);

} // namespace shard::ui::themes

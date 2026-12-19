// Theme API 1 validation, ported from app/src/shared/themes.ts (logic only).
// Values are validated before becoming CSS or attributes. ui/src/themes loads
// and shows themes.
#pragma once

#include <nlohmann/json.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace shard::themes {

inline constexpr int kThemeApiVersion = 1;

struct ThemeMeta {
  std::string id;
  std::string name;
  std::optional<std::string> author;
  std::optional<std::string> version;
  std::optional<std::string> description;
  std::string kind = "custom"; // builtin | custom
  nlohmann::json settings = nullptr;
  std::optional<std::string> error;
};

struct ThemeOptionChoice {
  std::string value;
  std::string label;
};

struct ThemeOption {
  std::string type; // color | boolean | range | select
  std::string name;
  std::optional<std::string> description;
  // color: hex string, select: chosen value
  std::string stringDefault;
  bool boolDefault = false;
  double numberDefault = 0;
  double min = 0;
  double max = 0;
  double step = 1;
  std::string unit; // "" | px | rem | % | ms
  std::vector<ThemeOptionChoice> choices;
};

struct ThemeManifest {
  int schema = 1;
  std::optional<std::string> name;
  std::optional<std::string> author;
  std::optional<std::string> version;
  std::optional<std::string> description;
  std::optional<std::string> minShardVersion;
  std::vector<std::string> styles = {"theme.css"};
  std::map<std::string, ThemeOption> settings;
};

// string | double | bool
struct ThemeValue {
  enum class Kind { String, Number, Boolean } kind = Kind::String;
  std::string stringValue;
  double numberValue = 0;
  bool boolValue = false;

  static ThemeValue str(std::string v) { ThemeValue x; x.kind = Kind::String; x.stringValue = std::move(v); return x; }
  static ThemeValue num(double v) { ThemeValue x; x.kind = Kind::Number; x.numberValue = v; return x; }
  static ThemeValue boolean(bool v) { ThemeValue x; x.kind = Kind::Boolean; x.boolValue = v; return x; }
};

using ThemeValues = std::map<std::string, ThemeValue>;

std::string sanitizeThemeId(const std::string& id);
ThemeMeta parseThemeMeta(const std::string& css, const std::string& folder, const std::string& kind = "custom");

// Throws std::runtime_error with the same messages as the TypeScript parser.
ThemeManifest parseThemeManifest(const nlohmann::json& input, const std::string& appVersion);
ThemeValues normalizeThemeValues(const std::map<std::string, ThemeOption>& options, const nlohmann::json& input);
std::string themeOptionCss(const std::map<std::string, ThemeOption>& options, const nlohmann::json& input);

// Rewrites relative url(...) / @import references against `base`, skipping
// comments and unrelated strings (CSS escapes decoded first), matching the
// behavior of rewriteThemeUrls in shared/themes.ts.
std::string rewriteThemeUrls(const std::string& css, const std::string& base);

} // namespace shard::themes

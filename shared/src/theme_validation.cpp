#include "shard/themes/theme_validation.h"

#include "shard/util/json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace shard::themes {

namespace {

const std::regex kKeyPattern("^[a-z][a-z0-9-]{0,47}$");
const std::regex kHexColor("^#[0-9a-f]{6}$", std::regex::icase);
const std::regex kVersionPattern("^\\d+\\.\\d+\\.\\d+$");

const nlohmann::json& requireObject(const nlohmann::json& value)
{
  if (!value.is_object())
    throw std::runtime_error("Expected an object.");
  return value;
}

std::string requireText(const nlohmann::json& value, const std::string& field)
{
  if (!value.is_string())
    throw std::runtime_error("Invalid " + field + ".");
  const std::string raw = value.get<std::string>();
  const std::string trimmed = util::trimAscii(raw);
  if (trimmed.empty() || raw.size() > 500)
    throw std::runtime_error("Invalid " + field + ".");
  return trimmed;
}

std::string stringifyForError(const nlohmann::json& value)
{
  if (value.is_string())
    return value.get<std::string>();
  if (value.is_null())
    return "undefined";
  return value.dump();
}

bool endsWithCss(const std::string& file)
{
  if (file.size() < 4)
    return false;
  std::string tail = util::toLowerAscii(file.substr(file.size() - 4));
  return tail == ".css";
}

bool validStylesheetPath(const std::string& file)
{
  if (!endsWithCss(file))
    return false;
  if (file.find_first_of(":\\?#") != std::string::npos)
    return false;
  if (!file.empty() && file.front() == '/')
    return false;
  size_t start = 0;
  while (start <= file.size()) {
    const size_t pos = file.find('/', start);
    const std::string segment = file.substr(start, pos == std::string::npos ? std::string::npos : pos - start);
    if (segment.empty() || segment == "..")
      return false;
    if (pos == std::string::npos)
      break;
    start = pos + 1;
  }
  return true;
}

// --- CSS URL rewriting ------------------------------------------------------

bool isSpace(char c)
{
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

bool isAllowedUrlChar(unsigned char c)
{
  if (std::isalnum(c))
    return true;
  switch (c) {
    case '-':
    case '.':
    case '_':
    case '~':
    case '!':
    case '$':
    case '&':
    case '\'':
    case '(':
    case ')':
    case '*':
    case '+':
    case ',':
    case ';':
    case '=':
    case ':':
    case '@':
    case '/':
    case '%':
      return true;
    default:
      return false;
  }
}

std::string percentEncodePath(const std::string& path)
{
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : path) {
    if (isAllowedUrlChar(c)) {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0xf]);
    }
  }
  return out;
}

std::string unescapeCss(const std::string& value)
{
  std::string out;
  for (size_t i = 0; i < value.size();) {
    const char c = value[i];
    if (c != '\\') {
      out.push_back(c);
      ++i;
      continue;
    }
    if (i + 1 >= value.size())
      break;
    const char next = value[i + 1];
    if (next == '\r' || next == '\n') {
      // Escaped newline (line continuation) disappears.
      i += 2;
      if (next == '\r' && i < value.size() && value[i] == '\n')
        ++i;
      continue;
    }
    if (std::isxdigit(static_cast<unsigned char>(next))) {
      size_t end = i + 1, digits = 0;
      uint32_t cp = 0;
      while (end < value.size() && digits < 6 && std::isxdigit(static_cast<unsigned char>(value[end]))) {
        const char h = value[end];
        cp = cp * 16 + (h >= '0' && h <= '9' ? h - '0' : (std::tolower(h) - 'a' + 10));
        ++end;
        ++digits;
      }
      if (end < value.size() && isSpace(value[end]))
        ++end;
      if (cp == 0 || cp > 0x10ffff)
        cp = 0xfffd;
      // UTF-8 encode.
      if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
      } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
      } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
      } else {
        out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
      }
      i = end;
      continue;
    }
    out.push_back(next);
    i += 2;
  }
  return out;
}

bool hasScheme(const std::string& url)
{
  if (url.empty() || !std::isalpha(static_cast<unsigned char>(url[0])))
    return false;
  size_t i = 1;
  while (i < url.size() && (std::isalnum(static_cast<unsigned char>(url[i])) || url[i] == '+' || url[i] == '-' ||
                            url[i] == '.'))
    ++i;
  return i < url.size() && url[i] == ':';
}

std::string resolveUrl(const std::string& value, const std::string& base)
{
  const std::string url = util::trimAscii(unescapeCss(value));
  if (url.empty())
    return url;
  if (hasScheme(url) || (url.size() >= 2 && url[0] == '/' && url[1] == '/') || url[0] == '#')
    return url;

  // Split base into scheme://authority and path.
  std::string origin;
  std::string basePath = "/";
  const size_t schemeEnd = base.find("://");
  if (schemeEnd != std::string::npos) {
    const size_t pathStart = base.find('/', schemeEnd + 3);
    if (pathStart == std::string::npos) {
      origin = base;
    } else {
      origin = base.substr(0, pathStart);
      basePath = base.substr(pathStart);
    }
  } else {
    basePath = base;
  }

  std::string suffix;
  std::string pathPart = url;
  const size_t hash = pathPart.find('#');
  if (hash != std::string::npos) {
    suffix = pathPart.substr(hash) + suffix;
    pathPart.resize(hash);
  }
  const size_t query = pathPart.find('?');
  if (query != std::string::npos) {
    suffix = pathPart.substr(query) + suffix;
    pathPart.resize(query);
  }

  std::string combined;
  if (!pathPart.empty() && pathPart[0] == '/') {
    combined = pathPart;
  } else {
    const size_t slash = basePath.rfind('/');
    const std::string dir = slash == std::string::npos ? "/" : basePath.substr(0, slash + 1);
    combined = dir + pathPart;
  }
  // Normalize . and .. segments (keep trailing slash state harmless).
  std::vector<std::string> segments;
  size_t start = 0;
  while (start <= combined.size()) {
    const size_t pos = combined.find('/', start);
    const std::string seg = combined.substr(start, pos == std::string::npos ? std::string::npos : pos - start);
    if (seg.empty() || seg == ".") {
      // skip
    } else if (seg == "..") {
      if (!segments.empty())
        segments.pop_back();
    } else {
      segments.push_back(seg);
    }
    if (pos == std::string::npos)
      break;
    start = pos + 1;
  }
  std::string normalized = "/";
  for (size_t i = 0; i < segments.size(); ++i) {
    if (i)
      normalized += '/';
    normalized += segments[i];
  }
  if (combined.size() > 1 && combined.back() == '/' && normalized.size() > 1)
    normalized += '/';
  return origin + percentEncodePath(normalized) + suffix;
}

std::string readQuoted(const std::string& css, size_t quotePos, size_t& endPos)
{
  const char quote = css[quotePos];
  std::string raw;
  size_t i = quotePos + 1;
  while (i < css.size()) {
    const char c = css[i];
    if (c == '\\' && i + 1 < css.size()) {
      raw.push_back(c);
      raw.push_back(css[i + 1]);
      i += 2;
      continue;
    }
    if (c == quote) {
      ++i;
      endPos = i;
      return raw;
    }
    if (c == '\n' || c == '\r') {
      // Unterminated string: caller treats as not matched.
      endPos = std::string::npos;
      return {};
    }
    raw.push_back(c);
    ++i;
  }
  endPos = std::string::npos;
  return {};
}

// What follows "@key" on its line, up to a '*'. By hand: regular expressions
// use up the stack with a long line, in GCC and in older versions of MSVC.
std::string commentField(const std::string& comment, const std::string& key)
{
  for (size_t at = comment.find('@'); at != std::string::npos; at = comment.find('@', at + 1)) {
    const size_t start = at + 1 + key.size();
    if (start >= comment.size() || !std::equal(key.begin(), key.end(), comment.begin() + static_cast<std::ptrdiff_t>(at) + 1,
                                               [](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); }))
      continue;
    const size_t end = std::min(comment.find_first_of("\r\n*", start), comment.size());
    if (start == end || !std::isspace(static_cast<unsigned char>(comment[start])))
      continue;
    if (std::string value = util::trimAscii(comment.substr(start, end - start)); !value.empty())
      return value;
  }
  return {};
}

} // namespace

std::string sanitizeThemeId(const std::string& id)
{
  std::string trimmed = util::trimAscii(id);
  std::string out;
  for (unsigned char c : trimmed) {
    const char lower = static_cast<char>(std::tolower(c));
    if ((lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9') || lower == '_' || lower == '-')
      out.push_back(lower);
    else
      out.push_back('-');
  }
  size_t begin = 0, end = out.size();
  while (begin < end && out[begin] == '-')
    ++begin;
  while (end > begin && out[end - 1] == '-')
    --end;
  out = out.substr(begin, end - begin);
  return out.empty() ? "default" : out;
}

ThemeMeta parseThemeMeta(const std::string& css, const std::string& folder, const std::string& kind)
{
  ThemeMeta meta;
  meta.id = sanitizeThemeId(folder);
  meta.name = folder;
  meta.kind = kind;

  std::string comment;
  size_t start = css.starts_with("\xEF\xBB\xBF") ? 3 : 0;
  while (start < css.size() && std::isspace(static_cast<unsigned char>(css[start])))
    ++start;
  if (css.compare(start, 3, "/**") == 0)
    if (const size_t end = css.find("*/", start + 3); end != std::string::npos)
      comment = css.substr(start + 3, end - start - 3);

  const char* keys[] = {"name", "author", "version", "description"};
  for (const char* key : keys) {
    std::string value = commentField(comment, key);
    if (value.empty())
      continue;
    if (value.size() > 500)
      value.resize(500);
    const std::string k = key;
    if (k == "name")
      meta.name = value;
    else if (k == "author")
      meta.author = value;
    else if (k == "version")
      meta.version = value;
    else if (k == "description")
      meta.description = value;
  }
  return meta;
}

ThemeManifest parseThemeManifest(const nlohmann::json& input, const std::string& appVersion)
{
  const auto& raw = requireObject(input);
  if (!raw.contains("schema") || !raw["schema"].is_number() ||
      raw["schema"].get<double>() != static_cast<double>(kThemeApiVersion)) {
    const nlohmann::json schema = raw.contains("schema") ? raw["schema"] : nlohmann::json();
    throw std::runtime_error("Unsupported theme schema " + stringifyForError(schema) + "; Shard supports schema 1.");
  }

  ThemeManifest manifest;
  manifest.schema = 1;
  manifest.styles = {"theme.css"};

  for (const char* key : {"name", "author", "version", "description", "minShardVersion"}) {
    if (!raw.contains(key))
      continue;
    const std::string value = requireText(raw[key], key);
    const std::string k = key;
    if (k == "name")
      manifest.name = value;
    else if (k == "author")
      manifest.author = value;
    else if (k == "version")
      manifest.version = value;
    else if (k == "description")
      manifest.description = value;
    else if (k == "minShardVersion")
      manifest.minShardVersion = value;
  }

  if (manifest.minShardVersion) {
    if (!std::regex_match(*manifest.minShardVersion, kVersionPattern))
      throw std::runtime_error("minShardVersion must be a version such as 0.1.5.");
    std::vector<double> want;
    {
      std::stringstream ss(*manifest.minShardVersion);
      std::string part;
      while (std::getline(ss, part, '.'))
        want.push_back(std::strtod(part.c_str(), nullptr)); // any number of digits
    }
    std::vector<double> have(3, 0);
    {
      std::string current = appVersion;
      for (char& c : current)
        if (c == '-' || c == '.')
          c = '.';
      std::stringstream ss(current);
      std::string part;
      int index = 0;
      while (index < 3 && std::getline(ss, part, '.')) {
        try {
          have[index] = std::stod(part);
        } catch (...) {
          have[index] = 0;
        }
        ++index;
      }
    }
    int first = -1;
    for (size_t i = 0; i < want.size() && i < 3; ++i) {
      if (want[i] != have[i]) {
        first = static_cast<int>(i);
        break;
      }
    }
    if (first >= 0 && want[first] > have[first])
      throw std::runtime_error("Requires Shard " + *manifest.minShardVersion + " or newer.");
  }

  if (raw.contains("styles")) {
    const auto& styles = raw["styles"];
    if (!styles.is_array() || styles.empty() || styles.size() > 16)
      throw std::runtime_error("styles must contain 1–16 CSS paths.");
    manifest.styles.clear();
    for (const auto& item : styles) {
      const std::string file = requireText(item, "stylesheet path");
      if (!validStylesheetPath(file))
        throw std::runtime_error("Invalid stylesheet path: " + file);
      manifest.styles.push_back(file);
    }
  }

  if (raw.contains("settings")) {
    const auto& settings = requireObject(raw["settings"]);
    if (settings.size() > 32)
      throw std::runtime_error("A theme may declare at most 32 options.");
    for (auto it = settings.begin(); it != settings.end(); ++it) {
      const std::string& key = it.key();
      if (!std::regex_match(key, kKeyPattern) || key == "constructor" || key == "prototype")
        throw std::runtime_error("Invalid option key: " + key);
      const auto& option = requireObject(it.value());
      ThemeOption parsed;
      parsed.name = requireText(option.contains("name") ? option["name"] : nlohmann::json(), key + ".name");
      if (option.contains("description"))
        parsed.description = requireText(option["description"], key + ".description");
      if (!option.contains("type") || !option["type"].is_string())
        throw std::runtime_error(key + ": unsupported option type " + stringifyForError(option.contains("type") ? option["type"] : nlohmann::json()) + ".");
      parsed.type = option["type"].get<std::string>();
      if (parsed.type == "color") {
        if (!option.contains("default") || !option["default"].is_string() ||
            !std::regex_match(option["default"].get<std::string>(), kHexColor))
          throw std::runtime_error(key + ": use a six-digit hex color.");
        parsed.stringDefault = option["default"].get<std::string>();
      } else if (parsed.type == "boolean") {
        if (!option.contains("default") || !option["default"].is_boolean())
          throw std::runtime_error(key + ": default must be true or false.");
        parsed.boolDefault = option["default"].get<bool>();
      } else if (parsed.type == "range") {
        const auto num = [&](const char* field, bool required, double fallback) -> double {
          if (!option.contains(field)) {
            if (required)
              return std::numeric_limits<double>::quiet_NaN();
            return fallback;
          }
          if (!option[field].is_number())
            return std::numeric_limits<double>::quiet_NaN();
          return option[field].get<double>();
        };
        const double min = num("min", true, 0);
        const double max = num("max", true, 0);
        const double initial = num("default", true, 0);
        const double step = num("step", false, 1);
        if (!std::isfinite(min) || !std::isfinite(max) || !std::isfinite(initial) || !std::isfinite(step) ||
            min >= max || step <= 0 || initial < min || initial > max)
          throw std::runtime_error(key + ": invalid range bounds, step, or default.");
        std::string unit = "";
        if (option.contains("unit")) {
          if (!option["unit"].is_string())
            throw std::runtime_error(key + ": unsupported range unit.");
          unit = option["unit"].get<std::string>();
        }
        if (unit != "" && unit != "px" && unit != "rem" && unit != "%" && unit != "ms")
          throw std::runtime_error(key + ": unsupported range unit.");
        parsed.min = min;
        parsed.max = max;
        parsed.numberDefault = initial;
        parsed.step = step;
        parsed.unit = unit;
      } else if (parsed.type == "select") {
        if (!option.contains("choices") || !option["choices"].is_array() || option["choices"].empty() ||
            option["choices"].size() > 20)
          throw std::runtime_error(key + ": provide 1–20 choices.");
        std::set<std::string> seen;
        for (const auto& c : option["choices"]) {
          const auto& choice = requireObject(c);
          if (!choice.contains("value") || !choice["value"].is_string() ||
              !std::regex_match(choice["value"].get<std::string>(), kKeyPattern))
            throw std::runtime_error(key + ": choice values must be lowercase CSS identifiers.");
          const std::string value = choice["value"].get<std::string>();
          const std::string label = requireText(choice.contains("label") ? choice["label"] : nlohmann::json(), key + ".label");
          if (!seen.insert(value).second)
            throw std::runtime_error(key + ": choices must be unique and include the default.");
          parsed.choices.push_back({value, label});
        }
        const std::string def = option.contains("default") && option["default"].is_string()
                                    ? option["default"].get<std::string>()
                                    : std::string();
        const bool hasDefault = option.contains("default") && option["default"].is_string() && seen.count(def) > 0;
        if (!hasDefault)
          throw std::runtime_error(key + ": choices must be unique and include the default.");
        parsed.stringDefault = def;
      } else {
        throw std::runtime_error(key + ": unsupported option type " + parsed.type + ".");
      }
      manifest.settings[key] = std::move(parsed);
    }
  }
  return manifest;
}

ThemeValues normalizeThemeValues(const std::map<std::string, ThemeOption>& options, const nlohmann::json& input)
{
  ThemeValues values;
  for (const auto& [key, option] : options) {
    ThemeValue result;
    if (option.type == "color") {
      result = ThemeValue::str(option.stringDefault);
    } else if (option.type == "boolean") {
      result = ThemeValue::boolean(option.boolDefault);
    } else if (option.type == "select") {
      result = ThemeValue::str(option.stringDefault);
    } else if (option.type == "range") {
      result = ThemeValue::num(option.numberDefault);
    }
    if (input.is_object() && input.contains(key)) {
      const auto& value = input[key];
      if (option.type == "color" && value.is_string() &&
          std::regex_match(value.get<std::string>(), kHexColor)) {
        result = ThemeValue::str(value.get<std::string>());
      } else if (option.type == "boolean" && value.is_boolean()) {
        result = ThemeValue::boolean(value.get<bool>());
      } else if (option.type == "select" && value.is_string()) {
        const std::string v = value.get<std::string>();
        for (const auto& choice : option.choices)
          if (choice.value == v) {
            result = ThemeValue::str(v);
            break;
          }
      } else if (option.type == "range" && value.is_number() && std::isfinite(value.get<double>())) {
        const double v = value.get<double>();
        double snapped = option.min + util::jsRound((v - option.min) / option.step) * option.step;
        snapped = std::max(option.min, std::min(option.max, snapped));
        // Number(x.toFixed(6)): round to six decimal places.
        const double rounded = std::round(snapped * 1000000.0) / 1000000.0;
        result = ThemeValue::num(rounded);
      }
    }
    values[key] = result;
  }
  return values;
}

std::string themeOptionCss(const std::map<std::string, ThemeOption>& options, const nlohmann::json& input)
{
  const ThemeValues values = normalizeThemeValues(options, input);
  std::string out = ":root {\n";
  bool first = true;
  for (const auto& [key, option] : options) {
    if (!first)
      out += "\n";
    first = false;
    out += "  --theme-" + key + ": ";
    const auto& value = values.at(key);
    if (value.kind == ThemeValue::Kind::Boolean) {
      out += value.boolValue ? "1" : "0";
    } else if (value.kind == ThemeValue::Kind::Number) {
      if (value.numberValue == std::floor(value.numberValue) && std::fabs(value.numberValue) < 1e15) {
        out += std::to_string(static_cast<int64_t>(value.numberValue));
      } else {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%.15g", value.numberValue);
        out += buffer;
      }
      if (option.type == "range")
        out += option.unit;
    } else {
      out += value.stringValue;
    }
    out += ";";
  }
  out += "\n}";
  return out;
}

std::string rewriteThemeUrls(const std::string& css, const std::string& base)
{
  std::string out;
  out.reserve(css.size() + 64);
  size_t i = 0;
  const size_t n = css.size();
  while (i < n) {
    // Comment
    if (css[i] == '/' && i + 1 < n && css[i + 1] == '*') {
      const size_t close = css.find("*/", i + 2);
      const size_t end = close == std::string::npos ? n : close + 2;
      out.append(css, i, end - i);
      i = end;
      continue;
    }
    // Quoted string
    if (css[i] == '"' || css[i] == '\'') {
      const char quote = css[i];
      size_t end = i + 1;
      while (end < n) {
        if (css[end] == '\\' && end + 1 < n) {
          end += 2;
          continue;
        }
        if (css[end] == quote) {
          ++end;
          break;
        }
        ++end;
      }
      out.append(css, i, end - i);
      i = end;
      continue;
    }
    // @import "<url>"
    if (css[i] == '@' && i + 7 <= n) {
      std::string word = css.substr(i, 7);
      for (char& c : word)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (word == "@import") {
        size_t j = i + 7;
        if (j < n && isSpace(css[j])) {
          while (j < n && isSpace(css[j]))
            ++j;
          if (j < n && (css[j] == '"' || css[j] == '\'')) {
            size_t end = std::string::npos;
            const std::string raw = readQuoted(css, j, end);
            if (end != std::string::npos) {
              const std::string resolved = resolveUrl(raw, base);
              out += "@import ";
              out += util::quoteJsonString(resolved);
              i = end;
              continue;
            }
          }
        }
      }
    }
    // url(...)
    if (i + 4 <= n) {
      std::string prefix = css.substr(i, 4);
      for (char& c : prefix)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      if (prefix == "url(") {
        size_t j = i + 4;
        while (j < n && isSpace(css[j]))
          ++j;
        std::string raw;
        bool closed = false;
        size_t end = std::string::npos;
        if (j < n && (css[j] == '"' || css[j] == '\'')) {
          const size_t afterQuote = j;
          raw = readQuoted(css, j, end);
          if (end == std::string::npos) {
            j = n;
          } else {
            j = end;
            while (j < n && isSpace(css[j]))
              ++j;
            if (j < n && css[j] == ')') {
              closed = true;
              end = j + 1;
            }
          }
          (void)afterQuote;
        } else {
          const size_t rawStart = j;
          while (j < n && css[j] != ')') {
            if (css[j] == '\\' && j + 1 < n) {
              j += 2;
              continue;
            }
            if (css[j] == '"' || css[j] == '\'') {
              // Unmatched quote inside a bare URL: treat as no match.
              j = n;
              break;
            }
            ++j;
          }
          if (j < n && css[j] == ')') {
            raw = css.substr(rawStart, j - rawStart);
            // Trim trailing whitespace inside raw (the regex's `\s*\)`).
            while (!raw.empty() && isSpace(raw.back()))
              raw.pop_back();
            closed = true;
            end = j + 1;
          }
        }
        if (closed) {
          const std::string resolved = resolveUrl(raw, base);
          out += "url(";
          out += util::quoteJsonString(resolved);
          out += ")";
          i = end;
          continue;
        }
      }
    }
    out.push_back(css[i]);
    ++i;
  }
  return out;
}

} // namespace shard::themes

// Small JSON helpers shared by contract and library code.
#pragma once

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace shard::util {

inline bool jsonNumber(const nlohmann::json& j, const char* key, double& out)
{
  if (!j.is_object() || !j.contains(key))
    return false;
  const auto& v = j[key];
  if (!v.is_number())
    return false;
  out = v.get<double>();
  return true;
}

inline double jsonNumberOr(const nlohmann::json& j, const char* key, double fallback)
{
  double v = 0;
  return jsonNumber(j, key, v) && std::isfinite(v) ? v : fallback;
}

inline int jsonIntOr(const nlohmann::json& j, const char* key, int fallback)
{
  if (!j.is_object() || !j.contains(key))
    return fallback;
  const auto& v = j[key];
  if (v.is_number_integer())
    return static_cast<int>(v.get<int64_t>());
  if (v.is_number_float())
    return static_cast<int>(v.get<double>());
  return fallback;
}

inline std::string jsonStringOr(const nlohmann::json& j, const char* key, const std::string& fallback)
{
  if (!j.is_object() || !j.contains(key) || !j[key].is_string())
    return fallback;
  return j[key].get<std::string>();
}

inline bool jsonBoolOr(const nlohmann::json& j, const char* key, bool fallback)
{
  if (!j.is_object() || !j.contains(key) || !j[key].is_boolean())
    return fallback;
  return j[key].get<bool>();
}

// JS Math.round semantics for the non-negative values used by Shard policies.
inline double jsRound(double x)
{
  return std::floor(x + 0.5);
}

inline double jsClamp(double value, double lo, double hi)
{
  return value < lo ? lo : value > hi ? hi : value;
}

// Trim ASCII whitespace (mirrors String.prototype.trim for ASCII inputs).
inline std::string trimAscii(const std::string& s)
{
  size_t begin = 0, end = s.size();
  while (begin < end && static_cast<unsigned char>(s[begin]) <= 0x20)
    ++begin;
  while (end > begin && static_cast<unsigned char>(s[end - 1]) <= 0x20)
    --end;
  return s.substr(begin, end - begin);
}

inline std::string toLowerAscii(std::string s)
{
  for (char& c : s)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return s;
}

// JSON string literal (like JSON.stringify for a plain string).
inline std::string quoteJsonString(const std::string& text)
{
  return nlohmann::json(text).dump();
}

} // namespace shard::util

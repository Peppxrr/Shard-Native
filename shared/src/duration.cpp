#include "shard/util/duration.h"

#include "shard/util/json.h"

#include <cmath>
#include <cstdio>

namespace shard::util {

namespace {

bool allDigits(const std::string& s)
{
  if (s.empty())
    return false;
  for (char c : s)
    if (c < '0' || c > '9')
      return false;
  return true;
}

bool allDigits1or2(const std::string& s)
{
  return !s.empty() && s.size() <= 2 && allDigits(s);
}

} // namespace

std::optional<int64_t> parseDuration(const std::string& input)
{
  const std::string text = toLowerAscii(trimAscii(input));
  if (text.empty())
    return std::nullopt;

  // Clock notation: 1:30 or 1:02:03
  const bool hasColon = text.find(':') != std::string::npos;
  if (hasColon) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
      const size_t pos = text.find(':', start);
      parts.push_back(text.substr(start, pos == std::string::npos ? pos : pos - start));
      if (pos == std::string::npos)
        break;
      start = pos + 1;
    }
    if (parts.size() >= 2 && parts.size() <= 3 && allDigits(parts[0])) {
      bool ok = true;
      int64_t total = 0;
      for (size_t i = 1; i < parts.size(); ++i) {
        if (!allDigits1or2(parts[i])) {
          ok = false;
          break;
        }
        if (std::stoi(parts[i]) >= 60) {
          ok = false;
          break;
        }
      }
      if (ok) {
        for (const auto& part : parts)
          total = total * 60 + std::stoll(part);
        return total;
      }
    }
    return std::nullopt;
  }

  // Token grammar: (\d+(\.\d+)?|\.\d+)\s*([a-z]*)\s* repeated, full match.
  size_t i = 0;
  double total = 0;
  bool any = false;
  while (i < text.size()) {
    // JS regex requires each match to start with a digit or '.' followed by digit.
    size_t numStart = i;
    bool sawDigit = false;
    bool sawDot = false;
    while (i < text.size()) {
      const char c = text[i];
      if (c >= '0' && c <= '9') {
        sawDigit = true;
        ++i;
      } else if (c == '.' && !sawDot && i + 1 < text.size() && text[i + 1] >= '0' && text[i + 1] <= '9') {
        sawDot = true;
        ++i;
      } else {
        break;
      }
    }
    if (!sawDigit) {
      // A stray '.' with no digit or other character: no match at all.
      return std::nullopt;
    }
    const double number = std::stod(text.substr(numStart, i - numStart));
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r'))
      ++i;
    const size_t unitStart = i;
    while (i < text.size() && text[i] >= 'a' && text[i] <= 'z')
      ++i;
    const std::string unit = text.substr(unitStart, i - unitStart);
    double scale = 1;
    if (!unit.empty()) {
      if (unit[0] == 'h')
        scale = 3600;
      else if (unit[0] == 'm')
        scale = 60;
      else if (unit[0] == 's')
        scale = 1;
      else
        return std::nullopt;
    }
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r'))
      ++i;
    total += number * scale;
    any = true;
  }
  if (!any || !std::isfinite(total))
    return std::nullopt;
  // JS Math.round for non-negative totals.
  return static_cast<int64_t>(std::floor(total + 0.5));
}

std::vector<DurationPart> durationParts(double seconds, bool coarse)
{
  const int64_t whole = static_cast<int64_t>(std::max(0.0, std::floor(seconds)));
  const int64_t h = whole / 3600;
  const int64_t m = (whole % 3600) / 60;
  const int64_t s = whole % 60;
  std::vector<DurationPart> parts;
  if (h)
    parts.push_back({h, 'h'});
  if (m || (coarse && h))
    parts.push_back({m, 'm'});
  if (s && !(coarse && h))
    parts.push_back({s, 's'});
  if (parts.empty())
    parts.push_back({0, 's'});
  return parts;
}

std::string formatDuration(double seconds, bool coarse)
{
  std::string out;
  for (const auto& part : durationParts(seconds, coarse)) {
    if (!out.empty())
      out += ' ';
    out += std::to_string(part.value);
    out += part.unit;
  }
  return out;
}

std::string formatDurationLong(double seconds)
{
  static const struct {
    char unit;
    const char* word;
  } kWords[] = {{'h', "hour"}, {'m', "minute"}, {'s', "second"}};
  std::string out;
  for (const auto& part : durationParts(seconds)) {
    if (!out.empty())
      out += ' ';
    const char* word = "second";
    for (const auto& entry : kWords)
      if (entry.unit == part.unit)
        word = entry.word;
    out += std::to_string(part.value);
    out += ' ';
    out += word;
    if (part.value != 1)
      out += 's';
  }
  return out;
}

} // namespace shard::util

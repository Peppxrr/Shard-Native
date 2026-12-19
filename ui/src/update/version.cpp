#include "version.h"

#include <algorithm>
#include <array>
#include <cstddef>

namespace shard::update {

namespace {

bool isDigit(char c)
{
  return c >= '0' && c <= '9';
}

bool isNumber(std::string_view text)
{
  return !text.empty() && std::all_of(text.begin(), text.end(), isDigit);
}

// Numeric parts are compared as text (length first), so no length of number
// can overflow.
int compareNumbers(std::string_view left, std::string_view right)
{
  if (left.size() != right.size())
    return left.size() < right.size() ? -1 : 1;
  return left.compare(right);
}

std::string_view takePart(std::string_view& rest, char separator)
{
  const size_t end = rest.find(separator);
  const std::string_view part = rest.substr(0, end);
  rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
  return part;
}

struct Parsed {
  std::array<std::string_view, 3> numbers;
  std::string_view tag;
};

bool parse(std::string_view text, Parsed& out)
{
  if (text.size() > 64)
    return false;
  const size_t dash = text.find('-');
  std::string_view core = text.substr(0, dash);
  if (std::count(core.begin(), core.end(), '.') != 2)
    return false;
  for (auto& number : out.numbers) {
    number = takePart(core, '.');
    if (!isNumber(number) || (number.size() > 1 && number.front() == '0'))
      return false;
  }
  if (dash == std::string_view::npos)
    return true;
  out.tag = text.substr(dash + 1);
  std::string_view rest = out.tag;
  if (rest.empty() || rest.back() == '.')
    return false;
  while (!rest.empty()) {
    const std::string_view part = takePart(rest, '.');
    const bool valid = !part.empty() && std::all_of(part.begin(), part.end(), [](char c) {
      return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
    });
    if (!valid || (isNumber(part) && part.size() > 1 && part.front() == '0'))
      return false;
  }
  return true;
}

int compareTags(std::string_view left, std::string_view right)
{
  // A version without a tag is newer than the same version with one.
  if (left.empty() || right.empty())
    return static_cast<int>(left.empty()) - static_cast<int>(right.empty());
  while (!left.empty() && !right.empty()) {
    const std::string_view a = takePart(left, '.'), b = takePart(right, '.');
    const bool aNumber = isNumber(a), bNumber = isNumber(b);
    const int order = aNumber && bNumber ? compareNumbers(a, b) : aNumber != bNumber ? (aNumber ? -1 : 1) : a.compare(b);
    if (order != 0)
      return order;
  }
  return static_cast<int>(!left.empty()) - static_cast<int>(!right.empty());
}

} // namespace

bool isStableVersion(std::string_view text)
{
  Parsed parsed;
  return parse(text, parsed) && text.find('-') == std::string_view::npos;
}

bool isValidVersion(std::string_view text)
{
  Parsed parsed;
  return parse(text, parsed);
}

int compareVersions(std::string_view left, std::string_view right)
{
  Parsed a, b;
  if (!parse(left, a) || !parse(right, b))
    return 0;
  for (size_t i = 0; i < a.numbers.size(); ++i)
    if (const int order = compareNumbers(a.numbers[i], b.numbers[i]); order != 0)
      return order;
  return compareTags(a.tag, b.tag);
}

bool versionAtLeast(std::string_view current, std::string_view other)
{
  return isValidVersion(current) && isValidVersion(other) && compareVersions(current, other) >= 0;
}

} // namespace shard::update

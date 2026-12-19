#include "h264_units.h"

#include <algorithm>

namespace shard::exporter::h264 {

std::vector<Bytes> splitAnnexB(Bytes data)
{
  std::vector<Bytes> units;
  size_t start = data.size();
  for (size_t i = 0; i + 2 < data.size(); i++) {
    if (data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
      continue;
    if (start < i) {
      size_t end = i;
      while (end > start && data[end - 1] == 0) // the fourth start code byte and padding
        end--;
      units.push_back(data.subspan(start, end - start));
    }
    start = i + 3;
    i += 2;
  }
  if (start < data.size())
    units.push_back(data.subspan(start));
  return units;
}

std::vector<Bytes> splitLengthPrefixed(Bytes data)
{
  std::vector<Bytes> units;
  size_t at = 0;
  while (at + 4 <= data.size()) {
    const size_t length = (static_cast<size_t>(data[at]) << 24) | (static_cast<size_t>(data[at + 1]) << 16) |
                          (static_cast<size_t>(data[at + 2]) << 8) | data[at + 3];
    at += 4;
    if (length > data.size() - at)
      return {};
    if (length)
      units.push_back(data.subspan(at, length));
    at += length;
  }
  return units;
}

void appendUnit(std::vector<uint8_t>& target, Bytes unit)
{
  const size_t length = unit.size();
  for (const int shift : {24, 16, 8, 0})
    target.push_back(static_cast<uint8_t>(length >> shift));
  target.insert(target.end(), unit.begin(), unit.end());
}

int parameterSetId(Bytes unit)
{
  const int type = unitType(unit);
  // An SPS starts with three fixed bytes after its header. They can contain no
  // escape sequence, as the profile is never zero.
  const size_t from = type == kSps ? 4 : 1;
  // ue(v): as many leading zeros as there are bits behind the one.
  const size_t bits = unit.size() * 8;
  const auto bit = [&](size_t i) { return (unit[i / 8] >> (7 - i % 8)) & 1; };
  size_t at = from * 8;
  int zeros = 0;
  while (at < bits && !bit(at)) {
    at++;
    zeros++;
  }
  if (zeros > 8 || at + 1 + static_cast<size_t>(zeros) > bits)
    return -1;
  at++;
  int value = 0;
  for (int i = 0; i < zeros; i++)
    value = value * 2 + bit(at++);
  return (1 << zeros) - 1 + value;
}

bool Configuration::parse(Bytes data)
{
  *this = {};
  if (data.size() < 7 || data[0] != 1 || (data[4] & 3) != 3)
    return false;
  head.assign(data.begin(), data.begin() + 4);
  size_t at = 6;
  const auto read = [&](std::vector<std::vector<uint8_t>>& sets, int count) {
    for (int i = 0; i < count; i++) {
      if (at + 2 > data.size())
        return false;
      const size_t length = (static_cast<size_t>(data[at]) << 8) | data[at + 1];
      at += 2;
      if (length == 0 || length > data.size() - at)
        return false;
      const Bytes unit = data.subspan(at, length);
      sets.emplace_back(unit.begin(), unit.end());
      at += length;
    }
    return true;
  };
  if (!read(sps, data[5] & 0x1f) || at >= data.size())
    return false;
  const int count = data[at++];
  if (!read(pps, count) || sps.empty() || pps.empty())
    return false;
  tail.assign(data.begin() + static_cast<ptrdiff_t>(at), data.end());
  return true;
}

std::vector<uint8_t> Configuration::serialize() const
{
  std::vector<uint8_t> result = head;
  result.push_back(0xff); // 4 byte lengths
  result.push_back(static_cast<uint8_t>(0xe0 | sps.size()));
  const auto write = [&](const std::vector<uint8_t>& unit) {
    result.push_back(static_cast<uint8_t>(unit.size() >> 8));
    result.push_back(static_cast<uint8_t>(unit.size()));
    result.insert(result.end(), unit.begin(), unit.end());
  };
  for (const auto& unit : sps)
    write(unit);
  result.push_back(static_cast<uint8_t>(pps.size()));
  for (const auto& unit : pps)
    write(unit);
  result.insert(result.end(), tail.begin(), tail.end());
  return result;
}

} // namespace shard::exporter::h264

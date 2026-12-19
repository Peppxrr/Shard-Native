// The little of H.264's syntax that splicing needs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace shard::exporter::h264 {

using Bytes = std::span<const uint8_t>;

inline constexpr int kSlice = 1;
inline constexpr int kIdrSlice = 5;
inline constexpr int kSei = 6;
inline constexpr int kSps = 7;
inline constexpr int kPps = 8;
inline constexpr int kDelimiter = 9;

inline int unitType(Bytes unit) { return unit.empty() ? 0 : unit[0] & 0x1f; }

// Splits start-code separated (Annex B) data.
std::vector<Bytes> splitAnnexB(Bytes data);
// Splits data with 4 byte length prefixes, as stored in MP4. Empty when damaged.
std::vector<Bytes> splitLengthPrefixed(Bytes data);
void appendUnit(std::vector<uint8_t>& target, Bytes unit);

// seq_parameter_set_id of an SPS, pic_parameter_set_id of a PPS; -1: damaged.
int parameterSetId(Bytes unit);

// The decoder configuration stored in MP4 (avcC).
struct Configuration {
  std::vector<uint8_t> head; // version, profile, compatibility, level
  std::vector<std::vector<uint8_t>> sps;
  std::vector<std::vector<uint8_t>> pps;
  std::vector<uint8_t> tail; // chroma and bit depth of the higher profiles

  bool parse(Bytes data); // false unless it uses 4 byte lengths
  std::vector<uint8_t> serialize() const;
};

} // namespace shard::exporter::h264

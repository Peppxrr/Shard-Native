// readObu() and av1KeyFrame() derive from parse_obu_header() and
// obs_av1_keyframe() in libobs/obs-av1.c of OBS Studio 32.2.1
// (https://github.com/obsproject/obs-studio), whose header reads:
//
//   SPDX-FileCopyrightText: 2023 David Rosca <nowrep@gmail.com>
//   SPDX-License-Identifier: GPL-2.0-or-later
//
// "Or later" includes version 2, so the code may be part of this GPL-2.0
// project. Changes: bounds checks, the extension byte of OBUs without a size
// field, and key frames must be shown. Everything else here is original.
#include "replay/bitstream.h"

namespace shard::bitstream {

namespace {

constexpr int kObuSequenceHeader = 1;
constexpr int kObuFrameHeader = 3;
constexpr int kObuFrame = 6;

struct Obu {
  int type = 0;
  const uint8_t* payload = nullptr;
  size_t payloadSize = 0;
  size_t totalSize = 0; // header, optional size field and payload
};

bool readObu(const uint8_t* data, size_t size, Obu& obu)
{
  if (size < 1)
    return false;
  obu.type = (data[0] >> 3) & 0xf;
  const bool extension = data[0] & 0x4;
  const bool hasSize = data[0] & 0x2;
  size_t offset = extension ? 2 : 1;
  if (offset > size)
    return false;
  if (!hasSize) {
    obu.payloadSize = size - offset;
  } else {
    uint64_t value = 0;
    for (int i = 0;; ++i) { // leb128, at most eight bytes
      if (i == 8 || offset >= size)
        return false;
      const uint8_t byte = data[offset++];
      value |= static_cast<uint64_t>(byte & 0x7f) << (i * 7);
      if (!(byte & 0x80))
        break;
    }
    if (value > size - offset)
      return false;
    obu.payloadSize = static_cast<size_t>(value);
  }
  obu.payload = data + offset;
  obu.totalSize = offset + obu.payloadSize;
  return true;
}

struct Nal {
  const uint8_t* data = nullptr;
  size_t size = 0;
};

// Calls `visit` for every NAL unit of Annex B data, without its start code and
// trailing zero bytes.
template <class Visit> void forEachNal(const uint8_t* data, size_t size, Visit&& visit)
{
  const auto startCode = [&](size_t from) {
    for (size_t i = from; i + 3 <= size; ++i)
      if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
        return i;
    return size;
  };
  size_t start = startCode(0);
  while (start < size) {
    const size_t begin = start + 3;
    const size_t next = startCode(begin);
    size_t end = next;
    while (end > begin && data[end - 1] == 0)
      --end;
    if (end > begin)
      visit(Nal{data + begin, end - begin});
    start = next;
  }
}

void appendNal(std::vector<uint8_t>& out, const uint8_t* data, size_t size)
{
  static constexpr uint8_t kStartCode[] = {0, 0, 0, 1};
  out.insert(out.end(), kStartCode, kStartCode + sizeof(kStartCode));
  out.insert(out.end(), data, data + size);
}

// Big-endian reader that remembers running out of data.
struct Reader {
  const std::vector<uint8_t>& bytes;
  size_t at = 0;
  bool ok = true;

  unsigned u8()
  {
    if (at >= bytes.size()) {
      ok = false;
      return 0;
    }
    return bytes[at++];
  }
  unsigned u16()
  {
    const unsigned high = u8();
    return high << 8 | u8();
  }
  void nal(std::vector<uint8_t>& out)
  {
    const size_t size = u16();
    if (!ok || size > bytes.size() - at) {
      ok = false;
      return;
    }
    appendNal(out, bytes.data() + at, size);
    at += size;
  }
};

} // namespace

bool av1KeyFrame(const uint8_t* data, size_t size)
{
  Obu obu;
  while (size && readObu(data, size, obu)) {
    if ((obu.type == kObuFrame || obu.type == kObuFrameHeader) && obu.payloadSize) {
      // show_existing_frame(1) frame_type(2) show_frame(1)
      const uint8_t bits = obu.payload[0];
      const bool showExisting = bits & 0x80;
      const bool key = (bits & 0x60) == 0;
      const bool shown = bits & 0x10;
      return !showExisting && key && shown;
    }
    data += obu.totalSize;
    size -= obu.totalSize;
  }
  return false;
}

bool isEntryPoint(const std::string& codec, const EncodedPacket& packet)
{
  if (packet.kind != EncodedPacket::Kind::Video)
    return false;
  return codec == "av1" ? av1KeyFrame(packet.buffer.data.get(), packet.buffer.size) : packet.keyframe;
}

bool isAnnexB(const uint8_t* data, size_t size)
{
  return (size >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1) ||
         (size >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1);
}

std::vector<uint8_t> parameterSets(const std::string& codec, const uint8_t* data, size_t size)
{
  std::vector<uint8_t> out;
  if (codec == "av1") {
    Obu obu;
    while (size && readObu(data, size, obu)) {
      if (obu.type == kObuSequenceHeader) {
        out.assign(data, data + obu.totalSize);
        break;
      }
      data += obu.totalSize;
      size -= obu.totalSize;
    }
    return out;
  }
  const bool hevc = codec == "hevc";
  if (!isAnnexB(data, size))
    return out;
  forEachNal(data, size, [&](const Nal& nal) {
    const int type = hevc ? (nal.data[0] >> 1) & 0x3f : nal.data[0] & 0x1f;
    const bool wanted = hevc ? type >= 32 && type <= 34 : type == 7 || type == 8;
    if (wanted)
      appendNal(out, nal.data, nal.size);
  });
  return out;
}

std::vector<uint8_t> annexBFromRecord(const std::string& codec, const std::vector<uint8_t>& record)
{
  std::vector<uint8_t> out;
  Reader in{record};
  if (codec == "h264") {
    in.at = 5; // version, profile, compatibility, level, NAL length size
    const unsigned spsCount = in.u8() & 0x1f;
    for (unsigned i = 0; i < spsCount && in.ok; ++i)
      in.nal(out);
    const unsigned ppsCount = in.u8();
    for (unsigned i = 0; i < ppsCount && in.ok; ++i)
      in.nal(out);
  } else if (codec == "hevc") {
    in.at = 22; // fixed part of HEVCDecoderConfigurationRecord
    const unsigned arrays = in.u8();
    for (unsigned a = 0; a < arrays && in.ok; ++a) {
      in.u8(); // array_completeness and NAL type
      const unsigned count = in.u16();
      for (unsigned i = 0; i < count && in.ok; ++i)
        in.nal(out);
    }
  } else {
    in.ok = false;
  }
  if (!in.ok)
    out.clear();
  return out;
}

} // namespace shard::bitstream

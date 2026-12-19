// Minimal H.264/HEVC/AV1 bitstream inspection for the replay ring and the MP4
// writer. No FFmpeg types, so the ring's logic builds and tests without it.
#pragma once

#include "media/packet.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace shard::bitstream {

// True when a decoder can start at this AV1 temporal unit: its first frame is
// a shown key frame. NVENC AV1 reports keyframes as non-IDR picture types, so
// an encoder's keyframe flag alone once left the ring without any entry point:
// it never purged, and clips started in the middle of a GOP.
bool av1KeyFrame(const uint8_t* data, size_t size);

// Whether a decoder can start at `packet`, whatever the encoder claims.
bool isEntryPoint(const std::string& codec, const EncodedPacket& packet);

// True when H.264/HEVC data begins with an Annex B start code. MP4 style data
// begins with a NAL length instead.
bool isAnnexB(const uint8_t* data, size_t size);

// Parameter sets found inside an access unit: SPS and PPS (H.264), VPS, SPS
// and PPS (HEVC), both with start codes, or the AV1 sequence header OBU.
// Empty when the access unit carries none.
std::vector<uint8_t> parameterSets(const std::string& codec, const uint8_t* data, size_t size);

// The parameter sets of an avcC or hvcC record as Annex B; empty when the
// record is malformed.
std::vector<uint8_t> annexBFromRecord(const std::string& codec, const std::vector<uint8_t>& record);

} // namespace shard::bitstream

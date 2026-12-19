// Encoded media packets shared by the encoders, replay ring and muxers.
// No FFmpeg, GPU or OS types, so the ring and its tests build alone.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace shard {

// Immutable reference-counted payload. Encoders may alias their own buffer
// (AVBufferRef) through the shared_ptr deleter instead of copying.
struct PacketBuffer {
  std::shared_ptr<const uint8_t> data;
  size_t size = 0;

  static PacketBuffer copyOf(const uint8_t* bytes, size_t size);
};

struct EncodedPacket {
  enum class Kind : uint8_t { Video, Audio };

  Kind kind = Kind::Video;
  uint8_t track = 0;     // audio track index; 0 for video
  bool keyframe = false; // true decode entry point (AV1: parsed from the OBUs)
  // Ticks of 1/timebaseDen on the media clock (clock.h). Video: one tick per
  // output frame, so a dropped frame is a gap and never a repeat. Audio: one
  // tick per sample.
  int64_t pts = 0;
  int64_t dts = 0;
  int32_t timebaseDen = 0;
  int32_t duration = 0; // ticks
  int64_t dtsUs = 0;    // dts in microseconds on the media clock
  PacketBuffer buffer;
};

struct VideoStreamInfo {
  std::string codec;     // "h264" | "hevc" | "av1"
  std::string encoderId; // settings/contract id, e.g. "obs_nvenc_h264_tex"
  int width = 0;
  int height = 0;
  int fps = 0; // timebaseDen of video packets
  int bitrateKbps = 0;
  std::vector<uint8_t> extradata; // avcC/hvcC source parameter sets or av1C
};

struct AudioStreamInfo {
  std::string codec = "aac";
  std::string title; // stream title; audioTrackTitles() order
  int sampleRate = 48000;
  int channels = 2;
  int frameSize = 1024; // samples per packet
  std::vector<uint8_t> extradata;
};

struct MediaFormat {
  VideoStreamInfo video;
  std::vector<AudioStreamInfo> audio; // index = EncodedPacket::track
};

} // namespace shard

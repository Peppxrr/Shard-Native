// Media facts and edit plans shared by playback, previews and export.
// No FFmpeg types here.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shard::media {

struct VideoStreamDesc {
  int streamIndex = 0;
  std::string codec; // "h264" | "hevc" | "av1" | ...
  int width = 0;
  int height = 0;
  double fps = 0;
  bool tenBit = false;
  bool hdr = false; // PQ or HLG transfer
  int64_t bitrate = 0;
};

struct AudioStreamDesc {
  int streamIndex = 0; // absolute stream index in the file
  int audioIndex = 0;  // position among audio streams
  std::string codec;
  std::string name; // stream title ("Master", device or app name), may be empty
  int channels = 0;
  int sampleRate = 0;
};

struct MediaInfo {
  double durationSec = 0;
  int64_t sizeBytes = 0;
  std::string container;
  std::optional<VideoStreamDesc> video;
  std::vector<AudioStreamDesc> audio;
};

// Reads headers only. UTF-8 path. Any thread.
bool probe(const std::string& path, MediaInfo& info, std::string& error);

// Source range [sourceStart, sourceEnd) shown from timelineStart. Segments of
// one track never overlap; uncovered timeline time is black / silent.
struct Segment {
  double timelineStart = 0;
  double sourceStart = 0;
  double sourceEnd = 0;
  bool operator==(const Segment&) const = default;
};

struct AudioTrackPlan {
  int streamIndex = 0;
  std::string name;
  bool included = true;
  bool muted = false;
  double volume = 1.0; // 0..2
  std::vector<Segment> segments;
  bool operator==(const AudioTrackPlan&) const = default;
};

// One source file rearranged on a timeline: what the editor edits, the player
// plays and shard-export writes. A plain clip is one segment per track.
struct TimelinePlan {
  std::vector<Segment> video;
  std::vector<AudioTrackPlan> audio;
  bool operator==(const TimelinePlan&) const = default;

  static TimelinePlan wholeFile(const MediaInfo& info);
  double end() const; // last occupied timeline second
};

} // namespace shard::media

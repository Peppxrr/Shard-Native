// Decodes a saved clip for the end-to-end tests.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace scenario {

struct VideoFrame {
  double time = 0;   // seconds
  double luma = 0;   // mean, 0 to 255
  uint64_t hash = 0; // of a small version of the picture
};

struct AudioTrack {
  std::string codec;
  int rate = 0;
  double start = 0;          // seconds
  std::vector<float> samples; // mono
  int gaps = 0;              // places where the timestamps do not continue
  double end() const { return start + (rate ? static_cast<double>(samples.size()) / rate : 0); }
};

struct MediaFile {
  std::string error; // empty when everything decoded
  bool cut = false;  // an interrupted file ended inside a packet
  std::string videoCodec;
  int width = 0, height = 0;
  double duration = 0;
  std::vector<VideoFrame> video;
  std::vector<AudioTrack> audio;

  double videoEnd() const { return video.empty() ? 0 : video.back().time; }
};

// `interrupted`: the file was being written when its writer was killed, so its
// last packets may be cut off; decoding stops there without an error.
MediaFile readMedia(const std::string& path, bool interrupted = false);

// Moments when the picture turns white, and when the beep of a track starts.
std::vector<double> flashTimes(const MediaFile& file);
std::vector<double> beepTimes(const AudioTrack& track);

// Pairs each flash with the nearest beep.
struct Sync {
  int pairs = 0;
  double medianMs = 0; // positive: the sound is late
  double worstMs = 0;  // furthest from the median
};
Sync measureSync(const std::vector<double>& flashes, const std::vector<double>& beeps);

} // namespace scenario

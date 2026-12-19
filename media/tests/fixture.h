// Synthetic clips for the media and export tests. Every picture carries its own
// number as a pattern of large black and white blocks, so a test can tell which
// source frame it is looking at after any scaling or re-encoding.
#pragma once

#include "ff.h"
#include "shard/media/previews.h"

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fixture {

struct AudioTrack {
  std::string title;
  double frequency = 440;
  double amplitude = 0.25;
  // Tone bursts of this length at the start of every second; 0: continuous.
  double beepSec = 0;
  int channels = 2;
  int sampleRate = 48000;
};

struct Options {
  std::string encoder = "libx264"; // any FFmpeg video encoder
  int width = 320;
  int height = 180;
  int fps = 60;
  int frames = 240;
  int gop = 60;
  int bframes = 2;
  int bitrateKbps = 0; // 0: constant quality
  bool noise = false;  // detail that is hard to compress
  std::set<int> dropped; // frame numbers missing from the stream, as gaps in pts
  std::vector<AudioTrack> audio;
  bool tenBit = false;
  bool fragmented = false;
};

// Writes an MP4. Returns false with `error`, e.g. when the encoder's hardware
// is missing.
bool writeClip(const std::filesystem::path& path, const Options& options, std::string& error);

std::string utf8(const std::filesystem::path& path);

// The number in a picture, or -1 when it carries none (black filler).
int frameNumber(const AVFrame& frame); // software frames with an 8 or 10 bit luma plane
int frameNumber(const shard::media::Image& image);
double meanLuma(const shard::media::Image& image);

struct DecodedFrame {
  double seconds = 0;
  int number = -1;
  bool key = false;
};
// Decodes a whole file in software. `errors` counts damaged packets.
std::vector<DecodedFrame> decodeVideo(const std::filesystem::path& path, int* errors = nullptr);

// Decodes one audio stream as 48 kHz stereo, aligned to the file's start.
std::vector<float> decodeAudio(const std::filesystem::path& path, int audioIndex = 0);
double rms(const std::vector<float>& stereo, double fromSec, double toSec);
// Strength of one frequency, 0..1 of full scale.
double toneLevel(const std::vector<float>& stereo, double frequency, double fromSec, double toSec);

} // namespace fixture

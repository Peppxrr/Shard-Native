// Converts captured audio to 48 kHz stereo float with libswresample, using the
// channel rules of libobs' resampler: the channel count selects FFmpeg's
// default layout (except 4.1), surround is folded down with FFmpeg's default
// coefficients without normalization, and mono goes to both channels at full
// level.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct SwrContext;

namespace shard::audio {

struct CaptureFormat {
  int sampleRate = 48000;
  int channels = 2;
  bool fourPointOne = false; // 5 channels that are FL FR FC LFE BC, not 5.0
  bool operator==(const CaptureFormat&) const = default;
};

class FormatConverter {
public:
  FormatConverter() = default;
  ~FormatConverter();
  FormatConverter(const FormatConverter&) = delete;
  FormatConverter& operator=(const FormatConverter&) = delete;

  // Input is interleaved float. False with `error` when it cannot be handled.
  bool configure(const CaptureFormat& format, std::string& error);

  // Null `input` means silence. The result stays valid until the next call.
  // `delayFrames` is how far, in 48 kHz frames, the output starts before the
  // input: samples the resampler still held.
  struct Result {
    const float* samples = nullptr;
    uint32_t frames = 0;
    double delayFrames = 0;
  };
  Result convert(const float* input, uint32_t frames);

private:
  CaptureFormat format_;
  SwrContext* swr_ = nullptr; // null: the input already has the right format
  std::vector<float> output_;
  std::vector<float> silence_;
};

} // namespace shard::audio

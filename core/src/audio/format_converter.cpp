#include "audio/format_converter.h"

#include "audio/audio_engine.h"

extern "C" {
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libswresample/swresample.h>
}

#include <algorithm>

namespace shard::audio {

FormatConverter::~FormatConverter()
{
  swr_free(&swr_);
}

bool FormatConverter::configure(const CaptureFormat& format, std::string& error)
{
  swr_free(&swr_);
  format_ = format;
  if (format.channels < 1 || format.sampleRate < 1000) {
    error = "unsupported format";
    return false;
  }
  if (format.channels == kChannels && format.sampleRate == kSampleRate)
    return true;

  AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  AVChannelLayout input = {};
  // libobs knows at most 8 channels. Larger interfaces (studio hardware,
  // virtual mixers) carry independent channels, of which the first two are the
  // main pair.
  const bool discrete = format.channels > 8;
  if (discrete) {
    input.order = AV_CHANNEL_ORDER_UNSPEC;
    input.nb_channels = format.channels;
  } else if (format.fourPointOne && format.channels == 5) {
    input = AVChannelLayout(AV_CHANNEL_LAYOUT_4POINT1);
  } else {
    av_channel_layout_default(&input, format.channels);
  }
  int result = swr_alloc_set_opts2(&swr_, &stereo, AV_SAMPLE_FMT_FLT, kSampleRate, &input, AV_SAMPLE_FMT_FLT,
                                   format.sampleRate, 0, nullptr);
  if (result >= 0 && format.channels == 1) {
    const double matrix[] = {1, 1};
    result = swr_set_matrix(swr_, matrix, 1);
  } else if (result >= 0 && discrete) {
    std::vector<double> matrix(static_cast<size_t>(format.channels) * 2);
    matrix[0] = 1;                                           // left from channel 0
    matrix[static_cast<size_t>(format.channels) + 1] = 1; // right from channel 1
    result = swr_set_matrix(swr_, matrix.data(), format.channels);
  }
  if (result >= 0)
    result = swr_init(swr_);
  av_channel_layout_uninit(&input);
  if (result < 0) {
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(result, text, sizeof(text));
    error = std::string("swresample: ") + text;
    swr_free(&swr_);
    return false;
  }
  return true;
}

FormatConverter::Result FormatConverter::convert(const float* input, uint32_t frames)
{
  if (!swr_)
    return {input, frames, 0};
  if (!input) {
    silence_.resize(std::max(silence_.size(), static_cast<size_t>(frames) * static_cast<size_t>(format_.channels)));
    input = silence_.data();
  }
  Result result;
  result.delayFrames = static_cast<double>(swr_get_delay(swr_, 1'000'000'000)) * 0.000048;
  const int capacity = swr_get_out_samples(swr_, static_cast<int>(frames));
  if (capacity <= 0)
    return {};
  output_.resize(std::max(output_.size(), static_cast<size_t>(capacity) * kChannels));
  auto* out = reinterpret_cast<uint8_t*>(output_.data());
  const auto* in = reinterpret_cast<const uint8_t*>(input);
  const int converted = swr_convert(swr_, &out, capacity, &in, static_cast<int>(frames));
  if (converted <= 0)
    return {};
  result.samples = output_.data();
  result.frames = static_cast<uint32_t>(converted);
  return result;
}

} // namespace shard::audio

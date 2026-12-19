#include "services/sounds.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
}

#include <stdexcept>

namespace shard::ui::services {

namespace {

constexpr int kRate = 48000;
constexpr size_t kMaxSamples = size_t{kRate} * 2 * 60;

struct Decoder {
  AVFormatContext* file = nullptr;
  AVCodecContext* codec = nullptr;
  SwrContext* resampler = nullptr;
  AVPacket* packet = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  ~Decoder()
  {
    av_frame_free(&frame);
    av_packet_free(&packet);
    swr_free(&resampler);
    avcodec_free_context(&codec);
    avformat_close_input(&file);
  }
};

void check(int result)
{
  if (result < 0)
    throw std::runtime_error("This file cannot be played as a sound");
}

} // namespace

platform::SoundData decodeSound(const std::string& path)
{
  Decoder d;
  check(avformat_open_input(&d.file, path.c_str(), nullptr, nullptr));
  check(avformat_find_stream_info(d.file, nullptr));
  const AVCodec* decoder = nullptr;
  const int stream = av_find_best_stream(d.file, AVMEDIA_TYPE_AUDIO, -1, -1, &decoder, 0);
  check(stream);
  d.codec = avcodec_alloc_context3(decoder);
  check(avcodec_parameters_to_context(d.codec, d.file->streams[stream]->codecpar));
  check(avcodec_open2(d.codec, decoder, nullptr));

  const AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
  auto samples = std::make_shared<std::vector<float>>();
  const auto convert = [&](const AVFrame* frame) {
    const int room = swr_get_out_samples(d.resampler, frame ? frame->nb_samples : 0);
    const size_t before = samples->size();
    samples->resize(before + static_cast<size_t>(room) * 2);
    auto* out = reinterpret_cast<uint8_t*>(samples->data() + before);
    const int written = swr_convert(d.resampler, &out, room, frame ? const_cast<const uint8_t**>(frame->extended_data) : nullptr,
                                    frame ? frame->nb_samples : 0);
    check(written);
    samples->resize(before + static_cast<size_t>(written) * 2);
  };
  const auto receive = [&] {
    while (avcodec_receive_frame(d.codec, d.frame) >= 0) {
      if (!d.resampler) {
        // From the first frame: some headers only say the truth there.
        check(swr_alloc_set_opts2(&d.resampler, &stereo, AV_SAMPLE_FMT_FLT, kRate, &d.frame->ch_layout,
                                  static_cast<AVSampleFormat>(d.frame->format), d.frame->sample_rate, 0, nullptr));
        check(swr_init(d.resampler));
      }
      convert(d.frame);
      av_frame_unref(d.frame);
    }
  };
  while (samples->size() < kMaxSamples && av_read_frame(d.file, d.packet) >= 0) {
    if (d.packet->stream_index == stream && avcodec_send_packet(d.codec, d.packet) >= 0)
      receive();
    av_packet_unref(d.packet);
  }
  avcodec_send_packet(d.codec, nullptr);
  receive();
  if (d.resampler)
    convert(nullptr);
  if (samples->empty())
    throw std::runtime_error("This file has no sound");
  if (samples->size() > kMaxSamples)
    samples->resize(kMaxSamples);
  samples->shrink_to_fit();
  return samples;
}

} // namespace shard::ui::services

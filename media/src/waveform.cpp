#include "shard/media/previews.h"

#include "ff.h"

#include <algorithm>
#include <cmath>

namespace shard::media {

bool extractWaveform(const std::string& path, int streamIndex, int buckets, std::vector<float>& peaks,
                     std::string& error, const CancelFn& cancelled)
{
  if (buckets <= 0) {
    error = "Invalid waveform size";
    return false;
  }
  const ff::InputPtr input = ff::openInput(path, error, true);
  if (!input)
    return false;
  if (streamIndex < 0 || streamIndex >= static_cast<int>(input->nb_streams) ||
      input->streams[streamIndex]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
    error = "Invalid audio stream";
    return false;
  }
  for (unsigned i = 0; i < input->nb_streams; i++)
    input->streams[i]->discard = static_cast<int>(i) == streamIndex ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  const AVStream* stream = input->streams[streamIndex];
  const double duration = ff::durationSeconds(input.get());
  if (duration <= 0) {
    error = "Invalid clip duration";
    return false;
  }
  const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
  ff::CodecPtr decoder(codec ? avcodec_alloc_context3(codec) : nullptr);
  ff::PacketPtr packet = ff::makePacket();
  ff::FramePtr frame = ff::makeFrame();
  if (!decoder || !packet || !frame) {
    error = std::string("No decoder for ") + avcodec_get_name(stream->codecpar->codec_id);
    return false;
  }
  avcodec_parameters_to_context(decoder.get(), stream->codecpar);
  decoder->pkt_timebase = stream->time_base;
  decoder->thread_count = 1;
  if (const int result = avcodec_open2(decoder.get(), codec, nullptr); result < 0) {
    error = std::string("Could not start the ") + codec->name + " decoder: " + ff::errorText(result);
    return false;
  }

  peaks.assign(static_cast<size_t>(buckets), 0.0f);
  const int64_t start = ff::startOffset(input.get(), stream);
  const double bucketsPerSecond = buckets / duration;
  ff::SwrPtr plain; // to interleaved float, same channels and rate
  int channels = 0;
  std::vector<float> samples;
  int64_t next = 0; // stream time in samples, for frames without a timestamp

  const auto consume = [&] {
    while (avcodec_receive_frame(decoder.get(), frame.get()) >= 0) {
      if (!plain) {
        SwrContext* raw = nullptr;
        AVChannelLayout layout;
        if (frame->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
          av_channel_layout_default(&layout, frame->ch_layout.nb_channels);
        else
          av_channel_layout_copy(&layout, &frame->ch_layout);
        swr_alloc_set_opts2(&raw, &layout, AV_SAMPLE_FMT_FLT, frame->sample_rate, &layout,
                            static_cast<AVSampleFormat>(frame->format), frame->sample_rate, 0, nullptr);
        av_channel_layout_uninit(&layout);
        plain.reset(raw);
        channels = frame->ch_layout.nb_channels;
        if (!raw || swr_init(raw) < 0)
          return false;
      }
      if (frame->pts != AV_NOPTS_VALUE)
        next = av_rescale_q(frame->pts - start, stream->time_base, AVRational{1, frame->sample_rate});
      const int capacity = std::max(swr_get_out_samples(plain.get(), frame->nb_samples), frame->nb_samples);
      samples.resize(static_cast<size_t>(capacity) * static_cast<size_t>(channels));
      auto* target = reinterpret_cast<uint8_t*>(samples.data());
      const int count = swr_convert(plain.get(), &target, capacity, frame->extended_data, frame->nb_samples);
      const double bucketsPerSample = bucketsPerSecond / frame->sample_rate;
      for (int i = 0; i < count; i++) {
        const double bucket = static_cast<double>(next + i) * bucketsPerSample;
        if (bucket < 0)
          continue;
        float& peak = peaks[static_cast<size_t>(std::min<double>(bucket, buckets - 1))];
        for (int channel = 0; channel < channels; channel++) {
          const float value = std::abs(samples[static_cast<size_t>(i * channels + channel)]);
          if (value > peak) // also false for NaN
            peak = value;
        }
      }
      next += frame->nb_samples;
      av_frame_unref(frame.get());
    }
    return true;
  };

  bool converted = true;
  for (int packets = 0; converted; packets++) {
    if (packets % 64 == 0 && cancelled && cancelled()) {
      error = "Cancelled";
      return false;
    }
    if (av_read_frame(input.get(), packet.get()) < 0)
      break;
    if (packet->stream_index == streamIndex) {
      avcodec_send_packet(decoder.get(), packet.get());
      converted = consume();
    }
    av_packet_unref(packet.get());
  }
  if (converted) {
    avcodec_send_packet(decoder.get(), nullptr);
    converted = consume();
  }
  if (!converted) {
    error = "Could not convert the audio";
    return false;
  }
  for (float& peak : peaks)
    peak = std::min(peak, 1.0f);
  return true;
}

} // namespace shard::media

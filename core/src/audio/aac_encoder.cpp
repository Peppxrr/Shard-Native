// AAC-LC through FFmpeg's native encoder, configured like the old core's
// obs-ffmpeg "ffmpeg_aac".
//
// The encoder looks one frame ahead: it returns nothing for the first block,
// and every packet decodes to audio that starts `initial_padding` (1024)
// samples before the block that completed it. FFmpeg carries that in the
// timestamps, so block timestamps on the media clock come out as packet
// timestamps that already include the priming delay.
#include "audio/audio_engine.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
}

#include <algorithm>
#include <utility>

namespace shard::audio {

namespace {

std::string errorText(const char* what, int code)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof(text));
  return std::string(what) + ": " + text;
}

class Encoder final : public AacTrackEncoder {
public:
  Encoder(int track, const std::string& title) : track_(track) { stream_.title = title; }

  ~Encoder() override
  {
    av_packet_free(&packet_);
    av_frame_free(&frame_);
    avcodec_free_context(&context_);
  }

  bool open(int bitrateKbps, std::string& error)
  {
    const AVCodec* codec = avcodec_find_encoder_by_name("aac");
    if (!codec) {
      error = "FFmpeg was built without its AAC encoder";
      return false;
    }
    context_ = avcodec_alloc_context3(codec);
    frame_ = av_frame_alloc();
    packet_ = av_packet_alloc();
    if (!context_ || !frame_ || !packet_) {
      error = "out of memory";
      return false;
    }
    context_->bit_rate = static_cast<int64_t>(bitrateKbps) * 1000;
    context_->sample_rate = kSampleRate;
    context_->sample_fmt = AV_SAMPLE_FMT_FLTP;
    context_->time_base = {1, kSampleRate};
    context_->profile = AV_PROFILE_AAC_LOW;
    context_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER; // AudioSpecificConfig in extradata
    context_->thread_count = 1;
    av_channel_layout_default(&context_->ch_layout, kChannels);
    int result = avcodec_open2(context_, codec, nullptr);
    if (result < 0) {
      error = errorText("Could not open the AAC encoder", result);
      return false;
    }
    if (context_->frame_size != kBlockFrames || !context_->extradata || context_->extradata_size <= 0) {
      error = "Unexpected AAC encoder configuration";
      return false;
    }
    frame_->format = context_->sample_fmt;
    frame_->nb_samples = kBlockFrames;
    frame_->sample_rate = kSampleRate;
    result = av_channel_layout_copy(&frame_->ch_layout, &context_->ch_layout);
    if (result >= 0)
      result = av_frame_get_buffer(frame_, 0);
    if (result < 0) {
      error = errorText("Could not allocate an audio frame", result);
      return false;
    }
    stream_.sampleRate = kSampleRate;
    stream_.channels = kChannels;
    stream_.frameSize = kBlockFrames;
    stream_.extradata.assign(context_->extradata, context_->extradata + context_->extradata_size);
    return true;
  }

  const AudioStreamInfo& stream() const override { return stream_; }

  void encode(const MixBlock& block, const std::function<void(const EncodedPacket&)>& out) override
  {
    if (av_frame_make_writable(frame_) < 0)
      return;
    auto* left = reinterpret_cast<float*>(frame_->data[0]);
    auto* right = reinterpret_cast<float*>(frame_->data[1]);
    // A row that was just removed is silent until its track ends.
    const float* mix = track_ >= 0 && track_ < block.mixCount ? block.mixes[track_] : nullptr;
    if (mix) {
      for (int i = 0; i < kBlockFrames; i++) {
        left[i] = mix[i * 2];
        right[i] = mix[i * 2 + 1];
      }
    } else {
      std::fill_n(left, kBlockFrames, 0.0f);
      std::fill_n(right, kBlockFrames, 0.0f);
    }
    frame_->pts = block.firstSample;
    if (avcodec_send_frame(context_, frame_) < 0)
      return;
    while (avcodec_receive_packet(context_, packet_) == 0) {
      EncodedPacket encoded;
      encoded.kind = EncodedPacket::Kind::Audio;
      encoded.track = static_cast<uint8_t>(track_);
      encoded.keyframe = true;
      encoded.pts = encoded.dts = packet_->pts;
      encoded.timebaseDen = kSampleRate;
      encoded.duration = kBlockFrames;
      encoded.dtsUs = encoded.dts * 1000 / (kSampleRate / 1000);
      // The packet keeps FFmpeg's reference-counted buffer instead of copying.
      if (AVPacket* owned = av_packet_alloc()) {
        av_packet_move_ref(owned, packet_);
        encoded.buffer.size = static_cast<size_t>(owned->size);
        encoded.buffer.data = std::shared_ptr<const uint8_t>(owned->data, [owned](const uint8_t*) {
          AVPacket* release = owned;
          av_packet_free(&release);
        });
        out(encoded);
      } else {
        av_packet_unref(packet_);
      }
    }
  }

private:
  const int track_;
  AudioStreamInfo stream_;
  AVCodecContext* context_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVPacket* packet_ = nullptr;
};

} // namespace

std::unique_ptr<AacTrackEncoder> AacTrackEncoder::create(int track, const std::string& title, int bitrateKbps,
                                                         std::string& error)
{
  auto encoder = std::make_unique<Encoder>(track, title);
  if (!encoder->open(bitrateKbps, error))
    return nullptr;
  return encoder;
}

} // namespace shard::audio

// The AAC encoder against a decoder: stream description, timestamps with the
// priming delay, sample-accurate alignment, level, and a jump of the timeline.
#include "audio_test.h"

#include "audio/audio_engine.h"

extern "C" {
#include <libavcodec/avcodec.h>
}

#include <algorithm>
#include <cstring>
#include <map>
#include <random>
#include <vector>

using namespace shard;
using namespace shard::audio;

namespace {

// Decodes packets into a map from media clock sample to left/right value.
class Decoder {
public:
  explicit Decoder(const AudioStreamInfo& stream)
  {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
    context_ = avcodec_alloc_context3(codec);
    context_->sample_rate = stream.sampleRate;
    av_channel_layout_default(&context_->ch_layout, stream.channels);
    context_->extradata = static_cast<uint8_t*>(av_mallocz(stream.extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    std::memcpy(context_->extradata, stream.extradata.data(), stream.extradata.size());
    context_->extradata_size = static_cast<int>(stream.extradata.size());
    CHECK(avcodec_open2(context_, codec, nullptr) == 0);
  }
  ~Decoder() { avcodec_free_context(&context_); }

  void decode(const EncodedPacket& encoded)
  {
    AVPacket* packet = av_packet_alloc();
    CHECK(av_new_packet(packet, static_cast<int>(encoded.buffer.size)) == 0);
    std::memcpy(packet->data, encoded.buffer.data.get(), encoded.buffer.size);
    CHECK(avcodec_send_packet(context_, packet) == 0);
    AVFrame* frame = av_frame_alloc();
    while (avcodec_receive_frame(context_, frame) == 0) {
      CHECK(frame->format == AV_SAMPLE_FMT_FLTP && frame->nb_samples == 1024 && frame->ch_layout.nb_channels == 2);
      const auto* left = reinterpret_cast<const float*>(frame->data[0]);
      const auto* right = reinterpret_cast<const float*>(frame->data[1]);
      for (int i = 0; i < frame->nb_samples; i++)
        samples[encoded.pts + i] = {left[i], right[i]};
    }
    av_frame_free(&frame);
    av_packet_free(&packet);
  }

  std::map<int64_t, std::pair<float, float>> samples;

private:
  AVCodecContext* context_ = nullptr;
};

void testRoundTrip()
{
  std::string error;
  auto encoder = AacTrackEncoder::create(2, "Discord", 160, error);
  CHECK(encoder != nullptr);
  if (!encoder) {
    std::printf("%s\n", error.c_str());
    return;
  }
  // Everything a muxer needs is known before the first packet.
  const AudioStreamInfo& stream = encoder->stream();
  CHECK(stream.codec == "aac" && stream.title == "Discord" && stream.sampleRate == 48000 && stream.channels == 2 &&
        stream.frameSize == 1024);
  // AudioSpecificConfig: AAC-LC (2), 48 kHz (3), 2 channels.
  CHECK(stream.extradata.size() >= 2 && stream.extradata[0] == 0x11 && (stream.extradata[1] & 0xF8) == 0x90);

  // Low noise, so any misplacement shows up in the correlation.
  constexpr int kBlocks = 200;
  constexpr int64_t kFirst = 4'147'200'000; // one day of uptime
  std::mt19937 random(7);
  std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
  std::vector<float> mix(static_cast<size_t>(kBlocks) * kBlockFrames * 2);
  float left[2] = {}, right[2] = {};
  for (size_t i = 0; i < mix.size(); i += 2) {
    // Two poles at about 1.5 kHz: the encoder may replace high noise by other noise.
    left[0] += (noise(random) - left[0]) * 0.2f;
    left[1] += (left[0] - left[1]) * 0.2f;
    right[0] += (noise(random) - right[0]) * 0.2f;
    right[1] += (right[0] - right[1]) * 0.2f;
    mix[i] = left[1];
    mix[i + 1] = right[1];
  }

  std::vector<EncodedPacket> packets;
  constexpr int kJumpAt = 150;
  constexpr int64_t kJump = 1'024'000; // a sleeping machine skips time
  const auto blockStart = [&](int block) { return kFirst + block * kBlockFrames + (block >= kJumpAt ? kJump : 0); };
  for (int i = 0; i < kBlocks; i++) {
    MixBlock block;
    block.firstSample = blockStart(i);
    block.mixCount = 3;
    block.mixes[2] = mix.data() + static_cast<size_t>(i) * kBlockFrames * 2;
    encoder->encode(block, [&](const EncodedPacket& packet) { packets.push_back(packet); });
  }
  CHECK(packets.size() == kBlocks - 1);
  size_t bytes = 0;
  for (size_t i = 0; i < packets.size(); i++) {
    const EncodedPacket& packet = packets[i];
    // Packet i completes with block i + 1 and starts 1024 samples before block i.
    const int64_t expected = i == 0 ? kFirst - kBlockFrames : blockStart(static_cast<int>(i) - 1);
    CHECK(packet.kind == EncodedPacket::Kind::Audio && packet.track == 2 && packet.keyframe);
    CHECK(packet.pts == expected && packet.dts == packet.pts);
    CHECK(packet.timebaseDen == 48000 && packet.duration == 1024);
    CHECK(packet.dtsUs == packet.dts * 1000 / 48);
    bytes += packet.buffer.size;
  }
  const double kbps = static_cast<double>(bytes) * 8 / (static_cast<double>(packets.size()) * 1024 / 48000) / 1000;
  std::printf("bitrate: %.0f kbps\n", kbps);
  CHECK_VALUE(kbps, kbps > 120 && kbps < 185);

  Decoder decoder(stream);
  for (const EncodedPacket& packet : packets)
    decoder.decode(packet);
  // The priming frame is before the first block and silent.
  double priming = 0;
  for (int64_t at = kFirst - kBlockFrames; at < kFirst - 64; at++)
    priming = std::max(priming, std::abs(static_cast<double>(decoder.samples[at].first)));
  CHECK_VALUE(priming, priming < 0.05);

  const auto check = [&](int fromBlock, int toBlock) {
    int bestLag = 99;
    double best = -1, levelRatio = 0;
    for (int lag = -40; lag <= 40; lag++) {
      double product = 0, in = 0, out = 0;
      for (int64_t n = static_cast<int64_t>(fromBlock) * kBlockFrames; n < static_cast<int64_t>(toBlock) * kBlockFrames; n++) {
        const double a = mix[static_cast<size_t>(n) * 2];
        const int block = static_cast<int>(n / kBlockFrames);
        const double b = decoder.samples[blockStart(block) + n % kBlockFrames + lag].first;
        product += a * b;
        in += a * a;
        out += b * b;
      }
      const double correlation = product / std::sqrt(in * out);
      if (correlation > best) {
        best = correlation;
        bestLag = lag;
        levelRatio = std::sqrt(out / in);
      }
    }
    std::printf("blocks %d-%d: lag %d samples, correlation %.4f, level %.3f\n", fromBlock, toBlock, bestLag, best,
                levelRatio);
    CHECK(bestLag == 0);
    CHECK_VALUE(best, best > 0.98);
    CHECK_VALUE(levelRatio, levelRatio > 0.95 && levelRatio < 1.05);
  };
  check(2, 140);
  check(153, 195);
}

void testMissingMix()
{
  // A row that was just removed: the track stays valid and silent.
  std::string error;
  auto encoder = AacTrackEncoder::create(4, "Gone", 160, error);
  CHECK(encoder != nullptr);
  if (!encoder)
    return;
  std::vector<float> loud(kBlockFrames * 2, 0.5f);
  Decoder decoder(encoder->stream());
  for (int i = 0; i < 10; i++) {
    MixBlock block;
    block.firstSample = i * kBlockFrames;
    block.mixCount = 1;
    block.mixes[0] = loud.data();
    encoder->encode(block, [&](const EncodedPacket& packet) { decoder.decode(packet); });
  }
  CHECK(decoder.samples.size() == 9 * 1024);
  for (const auto& [at, value] : decoder.samples) {
    if (value.first != 0) {
      CHECK(!"missing mix is not silent");
      break;
    }
  }
}

} // namespace

int main()
{
  testRoundTrip();
  testMissingMix();
  return testResult("aac encoder");
}

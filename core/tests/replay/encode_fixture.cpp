// Encoding the test material.
#include "codec_fixture.h"

#include "replay_timing.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace shard::fixture {

void require(bool ok, const std::string& what)
{
  if (!ok)
    throw std::runtime_error("fixture: " + what);
}

namespace {

// The counter sits in the top row of blocks and, inverted, in the second one;
// below them a moving gradient keeps the encoder busy.
void paint(AVFrame* frame, int tick)
{
  for (int y = 0; y < kHeight; ++y) {
    uint8_t* row = frame->data[0] + static_cast<ptrdiff_t>(y) * frame->linesize[0];
    for (int x = 0; x < kWidth; ++x) {
      if (y < 2 * kBlock) {
        const bool bit = (tick >> (x / kBlock)) & 1;
        row[x] = bit == (y < kBlock) ? 210 : 40;
      } else {
        row[x] = static_cast<uint8_t>(64 + ((x + y + tick * 3) & 127));
      }
    }
  }
  for (int plane = 1; plane < 3; ++plane)
    for (int y = 0; y < kHeight / 2; ++y)
      std::memset(frame->data[plane] + static_cast<ptrdiff_t>(y) * frame->linesize[plane], 128, kWidth / 2);
}

EncodedPacket convert(const AVPacket* packet, EncodedPacket::Kind kind, uint8_t track, int den)
{
  EncodedPacket out;
  out.kind = kind;
  out.track = track;
  out.keyframe = packet->flags & AV_PKT_FLAG_KEY;
  out.pts = packet->pts;
  out.dts = packet->dts;
  out.timebaseDen = den;
  out.duration = static_cast<int32_t>(packet->duration);
  out.dtsUs = replayRescale(out.dts, den, 1000000);
  out.buffer = PacketBuffer::copyOf(packet->data, static_cast<size_t>(packet->size));
  return out;
}

void encodeVideo(const EncodeSpec& spec, Material& out)
{
  const char* name = spec.codec == "h264" ? "libx264" : spec.codec == "hevc" ? "libx265" : "libsvtav1";
  const AVCodec* codec = avcodec_find_encoder_by_name(name);
  require(codec, std::string("no encoder ") + name);
  Ptr<AVCodecContext> context(avcodec_alloc_context3(codec));
  context->width = kWidth;
  context->height = kHeight;
  context->pix_fmt = AV_PIX_FMT_YUV420P;
  context->time_base = {1, spec.fps};
  context->framerate = {spec.fps, 1};
  context->gop_size = spec.gop;
  context->max_b_frames = spec.bframes;
  context->bit_rate = 400000;
  context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  context->color_primaries = AVCOL_PRI_BT709;
  context->color_trc = AVCOL_TRC_BT709;
  context->colorspace = AVCOL_SPC_BT709;
  context->color_range = AVCOL_RANGE_MPEG;
  context->thread_count = 2;
  const std::string bframes = std::to_string(spec.bframes);
  AVDictionary* options = nullptr;
  if (spec.codec == "h264") {
    av_dict_set(&options, "preset", "ultrafast", 0);
    av_dict_set(&options, "forced-idr", "1", 0);
    av_dict_set(&options, "x264-params", ("scenecut=0:b-adapt=0:bframes=" + bframes).c_str(), 0);
  } else if (spec.codec == "hevc") {
    av_dict_set(&options, "preset", "ultrafast", 0);
    av_dict_set(&options, "forced-idr", "1", 0);
    av_dict_set(&options, "x265-params",
                ("log-level=none:scenecut=0:open-gop=0:b-adapt=0:bframes=" + bframes).c_str(), 0);
  } else {
    av_dict_set(&options, "preset", "12", 0);
    av_dict_set(&options, "svtav1-params", "rc=2:pred-struct=1", 0); // CBR, low delay: dts == pts
  }
  const int opened = avcodec_open2(context.get(), codec, &options);
  av_dict_free(&options);
  require(opened >= 0, std::string("cannot open ") + name);

  VideoStreamInfo& info = out.format.video;
  info.codec = spec.codec;
  info.encoderId = std::string("test_") + name;
  info.width = kWidth;
  info.height = kHeight;
  info.fps = spec.fps;
  info.bitrateKbps = 400;
  info.extradata.assign(context->extradata, context->extradata + context->extradata_size);

  Ptr<AVPacket> packet(av_packet_alloc());
  const auto drain = [&] {
    while (avcodec_receive_packet(context.get(), packet.get()) >= 0) {
      packet->duration = 1;
      out.video.push_back(convert(packet.get(), EncodedPacket::Kind::Video, 0, spec.fps));
      av_packet_unref(packet.get());
    }
  };
  std::vector<int64_t> inputs;
  const int frames = static_cast<int>(spec.seconds * spec.fps);
  int lastKey = -spec.gop;
  for (int tick = 0; tick < frames; ++tick) {
    if (spec.dropped.count(tick))
      continue;
    Ptr<AVFrame> frame(av_frame_alloc());
    frame->width = kWidth;
    frame->height = kHeight;
    frame->format = AV_PIX_FMT_YUV420P;
    require(av_frame_get_buffer(frame.get(), 0) >= 0, "no frame memory");
    paint(frame.get(), tick);
    frame->pts = tick;
    // Like the real encode session: time, not the frame count, decides when a
    // keyframe is due.
    const bool key = tick - lastKey >= spec.gop;
    if (key)
      lastKey = tick;
    if (!spec.dropped.empty())
      frame->pict_type = key ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    require(avcodec_send_frame(context.get(), frame.get()) >= 0, "video encode failed");
    inputs.push_back(tick);
    drain();
  }
  avcodec_send_frame(context.get(), nullptr);
  drain();
  require(!out.video.empty(), "no video packets");

  // The real session's dts rule, which also holds across dropped frames: the
  // time of the frame `reorder` inputs earlier.
  size_t reorder = 0;
  for (size_t i = 0; i < out.video.size(); ++i) {
    const auto shown = std::lower_bound(inputs.begin(), inputs.end(), out.video[i].pts) - inputs.begin();
    reorder = std::max(reorder, i - std::min(i, static_cast<size_t>(shown)));
  }
  for (size_t i = 0; i < out.video.size(); ++i) {
    EncodedPacket& p = out.video[i];
    p.dts = i < reorder ? static_cast<int64_t>(i) - static_cast<int64_t>(reorder) : inputs[i - reorder];
    p.dtsUs = replayRescale(p.dts, spec.fps, 1000000);
    require(p.dts <= p.pts, "dts after pts");
  }
}

void encodeAudio(const EncodeSpec& spec, int track, Material& out)
{
  const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
  require(codec, "no AAC encoder");
  Ptr<AVCodecContext> context(avcodec_alloc_context3(codec));
  context->sample_rate = kRate;
  context->sample_fmt = AV_SAMPLE_FMT_FLTP;
  av_channel_layout_default(&context->ch_layout, 2);
  context->bit_rate = 160000;
  context->time_base = {1, kRate};
  context->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  require(avcodec_open2(context.get(), codec, nullptr) >= 0, "cannot open AAC");

  AudioStreamInfo info;
  info.title = trackTitle(track);
  info.sampleRate = kRate;
  info.channels = 2;
  info.frameSize = context->frame_size;
  info.extradata.assign(context->extradata, context->extradata + context->extradata_size);
  out.format.audio.push_back(info);
  auto& packets = out.audio.emplace_back();

  Ptr<AVPacket> packet(av_packet_alloc());
  const auto drain = [&] {
    while (avcodec_receive_packet(context.get(), packet.get()) >= 0) {
      packets.push_back(convert(packet.get(), EncodedPacket::Kind::Audio, static_cast<uint8_t>(track), kRate));
      av_packet_unref(packet.get());
    }
  };
  const double pitch = 700.0 + 400.0 * track;
  const auto total = static_cast<int64_t>(spec.seconds * kRate);
  for (int64_t at = 0; at + context->frame_size <= total; at += context->frame_size) {
    Ptr<AVFrame> frame(av_frame_alloc());
    frame->nb_samples = context->frame_size;
    frame->format = AV_SAMPLE_FMT_FLTP;
    frame->sample_rate = kRate;
    av_channel_layout_copy(&frame->ch_layout, &context->ch_layout);
    require(av_frame_get_buffer(frame.get(), 0) >= 0, "no audio memory");
    for (int i = 0; i < context->frame_size; ++i) {
      const int64_t phase = (at + i) % kRate;
      const double angle = 2 * 3.14159265358979 * pitch * static_cast<double>(phase) / kRate;
      const float value = phase < kRate / 10 ? 0.5f * static_cast<float>(std::cos(angle)) : 0.0f;
      reinterpret_cast<float*>(frame->data[0])[i] = value;
      reinterpret_cast<float*>(frame->data[1])[i] = value;
    }
    frame->pts = at;
    require(avcodec_send_frame(context.get(), frame.get()) >= 0, "audio encode failed");
    drain();
  }
  avcodec_send_frame(context.get(), nullptr);
  drain();
}

} // namespace

std::string trackTitle(int track)
{
  return track == 0 ? "Playback Mix" : "Track " + std::to_string(track) + " \xc3\xa9";
}

Material encode(const EncodeSpec& spec)
{
  Material out;
  av_log_set_level(AV_LOG_ERROR);
  encodeVideo(spec, out);
  for (int track = 0; track < spec.tracks; ++track)
    encodeAudio(spec, track, out);
  return out;
}

Material Material::at(int64_t tick) const
{
  Material out = *this;
  const auto move = [&](std::vector<EncodedPacket>& packets) {
    for (auto& packet : packets) {
      const int64_t offset = replayRescale(tick, format.video.fps, packet.timebaseDen);
      packet.pts += offset;
      packet.dts += offset;
      packet.dtsUs = replayRescale(packet.dts, packet.timebaseDen, 1000000);
    }
  };
  move(out.video);
  for (auto& track : out.audio)
    move(track);
  return out;
}

std::vector<EncodedPacket> Material::arrival(int64_t latencyUs) const
{
  std::vector<std::pair<int64_t, const EncodedPacket*>> order;
  for (const auto& packet : video)
    order.emplace_back(packet.dtsUs + latencyUs, &packet);
  for (const auto& track : audio)
    for (const auto& packet : track)
      order.emplace_back(packet.dtsUs, &packet);
  std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  std::vector<EncodedPacket> out;
  out.reserve(order.size());
  for (const auto& entry : order)
    out.push_back(*entry.second);
  return out;
}

} // namespace shard::fixture

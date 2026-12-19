#include "media_file.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <numbers>

namespace scenario {

namespace {

struct Decoder {
  AVStream* stream = nullptr;
  std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> context{nullptr, [](AVCodecContext* c) { avcodec_free_context(&c); }};
  std::unique_ptr<SwrContext, void (*)(SwrContext*)> mono{nullptr, [](SwrContext* s) { swr_free(&s); }};
  int track = -1; // index into MediaFile::audio
  int64_t nextPts = AV_NOPTS_VALUE;
};

std::string text(const char* what, int code)
{
  char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, buffer, sizeof buffer);
  return std::string(what) + ": " + buffer;
}

void addVideoFrame(const AVFrame& frame, const Decoder& decoder, MediaFile& file)
{
  VideoFrame out;
  out.time = static_cast<double>(frame.best_effort_timestamp) * av_q2d(decoder.stream->time_base);
  constexpr int kColumns = 320, kRows = 9; // 8 bit formats only
  double sum = 0;
  uint64_t hash = 1469598103934665603ull;
  for (int y = 0; y < kRows; ++y)
    for (int x = 0; x < kColumns; ++x) {
      const int px = (2 * x + 1) * frame.width / (2 * kColumns), py = (2 * y + 1) * frame.height / (2 * kRows);
      const uint8_t value = frame.data[0][py * frame.linesize[0] + px];
      sum += value;
      hash = (hash ^ value) * 1099511628211ull;
    }
  out.luma = sum / (kColumns * kRows);
  out.hash = hash;
  file.width = frame.width;
  file.height = frame.height;
  file.video.push_back(out);
}

void addAudioFrame(const AVFrame& frame, Decoder& decoder, MediaFile& file)
{
  AudioTrack& track = file.audio[static_cast<size_t>(decoder.track)];
  const int64_t pts = av_rescale_q(frame.pts, decoder.stream->time_base, {1, frame.sample_rate});
  if (decoder.nextPts == AV_NOPTS_VALUE) {
    track.rate = frame.sample_rate;
    track.start = static_cast<double>(pts) / frame.sample_rate;
    const AVChannelLayout layout = AV_CHANNEL_LAYOUT_MONO;
    SwrContext* swr = nullptr;
    swr_alloc_set_opts2(&swr, &layout, AV_SAMPLE_FMT_FLT, frame.sample_rate, &frame.ch_layout,
                        static_cast<AVSampleFormat>(frame.format), frame.sample_rate, 0, nullptr);
    decoder.mono.reset(swr);
    swr_init(swr);
  } else if (std::abs(pts - decoder.nextPts) > 1) {
    ++track.gaps;
  }
  decoder.nextPts = pts + frame.nb_samples;
  const size_t at = track.samples.size();
  track.samples.resize(at + static_cast<size_t>(frame.nb_samples));
  auto* out = reinterpret_cast<uint8_t*>(track.samples.data() + at);
  const int written = swr_convert(decoder.mono.get(), &out, frame.nb_samples, frame.extended_data, frame.nb_samples);
  track.samples.resize(at + static_cast<size_t>(std::max(0, written)));
}

} // namespace

MediaFile readMedia(const std::string& path, bool interrupted)
{
  MediaFile file;
  // Damage is reported through return values. Otherwise FFmpeg complains about
  // the track names its own muxer writes.
  av_log_set_level(AV_LOG_FATAL);
  AVFormatContext* input = nullptr;
  if (const int r = avformat_open_input(&input, path.c_str(), nullptr, nullptr); r < 0) {
    file.error = text("open", r);
    return file;
  }
  const std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> closeInput(input, [](AVFormatContext* c) { avformat_close_input(&c); });
  if (const int r = avformat_find_stream_info(input, nullptr); r < 0) {
    file.error = text("stream info", r);
    return file;
  }
  file.duration = static_cast<double>(input->duration) / AV_TIME_BASE;

  std::map<int, Decoder> decoders;
  for (unsigned i = 0; i < input->nb_streams; ++i) {
    AVStream* stream = input->streams[i];
    const auto type = stream->codecpar->codec_type;
    if (type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO)
      continue;
    Decoder& decoder = decoders[static_cast<int>(i)];
    decoder.stream = stream;
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    decoder.context.reset(avcodec_alloc_context3(codec));
    avcodec_parameters_to_context(decoder.context.get(), stream->codecpar);
    decoder.context->pkt_timebase = stream->time_base;
    decoder.context->thread_count = 4;
    decoder.context->err_recognition = AV_EF_EXPLODE;
    if (const int r = avcodec_open2(decoder.context.get(), codec, nullptr); r < 0) {
      file.error = text("open decoder", r);
      return file;
    }
    if (type == AVMEDIA_TYPE_VIDEO) {
      file.videoCodec = avcodec_get_name(stream->codecpar->codec_id);
    } else {
      decoder.track = static_cast<int>(file.audio.size());
      file.audio.push_back({});
      file.audio.back().codec = avcodec_get_name(stream->codecpar->codec_id);
    }
  }

  const std::unique_ptr<AVPacket, void (*)(AVPacket*)> packet(av_packet_alloc(), [](AVPacket* p) { av_packet_free(&p); });
  const std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });
  auto decode = [&](Decoder& decoder, const AVPacket* data) {
    int r = avcodec_send_packet(decoder.context.get(), data);
    while (r >= 0) {
      r = avcodec_receive_frame(decoder.context.get(), frame.get());
      if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
        return true;
      if (r < 0)
        break;
      if (decoder.track < 0)
        addVideoFrame(*frame, decoder, file);
      else
        addAudioFrame(*frame, decoder, file);
    }
    file.error = text("decode", r);
    return false;
  };
  int r = 0;
  while ((r = av_read_frame(input, packet.get())) >= 0) {
    const auto it = decoders.find(packet->stream_index);
    const bool ok = it == decoders.end() || decode(it->second, packet.get());
    av_packet_unref(packet.get());
    if (!ok && interrupted && !file.video.empty()) {
      file.error.clear();
      file.cut = true;
      return file;
    }
    if (!ok)
      return file;
  }
  if (r != AVERROR_EOF && interrupted && !file.video.empty())
    file.cut = true;
  else if (r != AVERROR_EOF)
    file.error = text("read", r);
  for (auto& [index, decoder] : decoders)
    if (!decode(decoder, nullptr))
      break;
  return file;
}

std::vector<double> flashTimes(const MediaFile& file)
{
  std::vector<double> times;
  for (size_t i = 1; i < file.video.size(); ++i)
    if (file.video[i].luma > 150 && file.video[i - 1].luma <= 150)
      times.push_back(file.video[i].time);
  return times;
}

std::vector<double> beepTimes(const AudioTrack& track)
{
  std::vector<double> times;
  if (!track.rate)
    return times;
  // Strength of the 1 kHz tone in 4 ms steps (Goertzel).
  const int step = track.rate / 250;
  const double omega = 2 * std::numbers::pi * 1000 / track.rate;
  const double coefficient = 2 * std::cos(omega);
  std::vector<double> level;
  for (size_t at = 0; at + static_cast<size_t>(step) <= track.samples.size(); at += static_cast<size_t>(step)) {
    double s1 = 0, s2 = 0;
    for (int i = 0; i < step; ++i) {
      const double s = track.samples[at + static_cast<size_t>(i)] + coefficient * s1 - s2;
      s2 = s1;
      s1 = s;
    }
    level.push_back(std::sqrt(std::max(0.0, s1 * s1 + s2 * s2 - coefficient * s1 * s2)) * 2 / step);
  }
  const double loudest = level.empty() ? 0 : *std::max_element(level.begin(), level.end());
  if (loudest < 0.0005)
    return times;
  for (size_t i = 5; i < level.size(); ++i)
    if (level[i] > loudest / 2 && *std::max_element(level.begin() + static_cast<long>(i) - 5, level.begin() + static_cast<long>(i)) <= loudest / 2)
      times.push_back(track.start + static_cast<double>(i) * step / track.rate);
  return times;
}

Sync measureSync(const std::vector<double>& flashes, const std::vector<double>& beeps)
{
  Sync sync;
  std::vector<double> offsets;
  for (const double flash : flashes) {
    double best = 1;
    for (const double beep : beeps)
      if (std::abs(beep - flash) < std::abs(best))
        best = beep - flash;
    if (std::abs(best) < 0.5)
      offsets.push_back(best * 1000);
  }
  if (offsets.empty())
    return sync;
  std::sort(offsets.begin(), offsets.end());
  sync.pairs = static_cast<int>(offsets.size());
  sync.medianMs = offsets[offsets.size() / 2];
  sync.worstMs = std::max(sync.medianMs - offsets.front(), offsets.back() - sync.medianMs);
  return sync;
}

} // namespace scenario

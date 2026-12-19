#include "fixture.h"

#include "audio_mixer.h"
#include "pixels.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace fixture {

using namespace shard::media;

namespace {

constexpr double kPi = 3.14159265358979323846;
// 16 blocks in two rows over the top half: 14 number bits, then a marker pair
// (white, black) that distinguishes picture 0 from a black filler.
constexpr int kColumns = 8;
constexpr int kRows = 2;
constexpr int kBits = kColumns * kRows;

bool blockIsWhite(int number, int block)
{
  if (block == kBits - 2)
    return true;
  if (block == kBits - 1)
    return false;
  return (number >> block) & 1;
}

template <class Luma>
int readNumber(int width, int height, const Luma& luma)
{
  int number = 0;
  for (int block = 0; block < kBits; block++) {
    const int x = (2 * (block % kColumns) + 1) * width / (2 * kColumns);
    const int y = (2 * (block / kColumns) + 1) * height / (4 * kRows);
    const bool white = luma(x, y) > 0.5;
    if (block >= kBits - 2) {
      if (white != (block == kBits - 2))
        return -1;
    } else if (white) {
      number |= 1 << block;
    }
  }
  return number;
}

void drawFrame(AVFrame& frame, int number, bool noise, bool tenBit)
{
  const int width = frame.width;
  const int height = frame.height;
  uint32_t random = 0x9e3779b9u * static_cast<uint32_t>(number + 1);
  for (int y = 0; y < height; y++) {
    uint8_t* row = frame.data[0] + static_cast<ptrdiff_t>(y) * frame.linesize[0];
    for (int x = 0; x < width; x++) {
      int value;
      if (y < height / 2) {
        const int block = (y * kRows * 2 / height) * kColumns + x * kColumns / width;
        value = blockIsWhite(number, block) ? 220 : 24;
      } else if (noise) {
        random = random * 1664525u + 1013904223u;
        value = 40 + static_cast<int>((random >> 24) * 3 / 4);
      } else {
        value = 40 + ((x + y + number * 3) & 127);
      }
      if (tenBit)
        reinterpret_cast<uint16_t*>(row)[x] = static_cast<uint16_t>(value * 4);
      else
        row[x] = static_cast<uint8_t>(value);
    }
  }
  for (int plane = 1; plane < 3; plane++) {
    const int value = plane == 1 ? 118 : 140;
    for (int y = 0; y < (height + 1) / 2; y++) {
      uint8_t* row = frame.data[plane] + static_cast<ptrdiff_t>(y) * frame.linesize[plane];
      if (tenBit)
        std::fill_n(reinterpret_cast<uint16_t*>(row), (width + 1) / 2, static_cast<uint16_t>(value * 4));
      else
        std::memset(row, value, static_cast<size_t>((width + 1) / 2));
    }
  }
}

struct Output {
  AVFormatContext* context = nullptr;
  ~Output()
  {
    if (context) {
      if (context->pb)
        avio_closep(&context->pb);
      avformat_free_context(context);
    }
  }
};

bool drain(AVCodecContext* encoder, AVStream* stream, AVFormatContext* output)
{
  ff::PacketPtr packet = ff::makePacket();
  while (avcodec_receive_packet(encoder, packet.get()) >= 0) {
    av_packet_rescale_ts(packet.get(), encoder->time_base, stream->time_base);
    packet->stream_index = stream->index;
    if (av_interleaved_write_frame(output, packet.get()) < 0)
      return false;
  }
  return true;
}

} // namespace

std::string utf8(const std::filesystem::path& path)
{
  const std::u8string text = path.u8string();
  return {text.begin(), text.end()};
}

bool writeClip(const std::filesystem::path& path, const Options& options, std::string& error)
{
  ff::init();
  const std::string file = utf8(path);
  Output output;
  if (avformat_alloc_output_context2(&output.context, nullptr, "mp4", file.c_str()) < 0) {
    error = "no muxer";
    return false;
  }
  const bool globalHeader = output.context->oformat->flags & AVFMT_GLOBALHEADER;

  const AVCodec* codec = avcodec_find_encoder_by_name(options.encoder.c_str());
  if (!codec) {
    error = "no encoder " + options.encoder;
    return false;
  }
  ff::CodecPtr video(avcodec_alloc_context3(codec));
  video->width = options.width;
  video->height = options.height;
  video->time_base = {1, options.fps};
  video->framerate = {options.fps, 1};
  video->gop_size = options.gop;
  video->max_b_frames = options.bframes;
  const bool nvenc = options.encoder.find("nvenc") != std::string::npos;
  video->pix_fmt = options.tenBit ? (nvenc ? AV_PIX_FMT_P010 : AV_PIX_FMT_YUV420P10) : AV_PIX_FMT_YUV420P;
  video->colorspace = AVCOL_SPC_BT709;
  video->color_primaries = AVCOL_PRI_BT709;
  video->color_trc = AVCOL_TRC_BT709;
  video->color_range = AVCOL_RANGE_MPEG;
  if (globalHeader)
    video->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if (options.bitrateKbps) {
    video->bit_rate = options.bitrateKbps * 1000LL;
    video->rc_max_rate = video->bit_rate * 3 / 2;
    video->rc_buffer_size = options.bitrateKbps * 2000;
  }
  AVDictionary* settings = nullptr;
  if (options.encoder == "libx264") {
    av_dict_set(&settings, "preset", "ultrafast", 0);
    av_dict_set(&settings, "x264-params", "scenecut=0:bframes=2:b-adapt=0", 0);
    if (!options.bframes)
      av_dict_set(&settings, "x264-params", "scenecut=0", 0);
  } else if (options.encoder == "libx265") {
    av_dict_set(&settings, "preset", "ultrafast", 0);
    av_dict_set(&settings, "x265-params", "log-level=error:open-gop=0:scenecut=0", 0);
  } else if (options.encoder == "libsvtav1") {
    av_dict_set(&settings, "preset", "10", 0);
    av_dict_set(&settings, "svtav1-params", "scd=0", 0);
  } else if (nvenc) {
    av_dict_set(&settings, "preset", "p4", 0);
    av_dict_set(&settings, "forced-idr", "1", 0);
  }
  int result = avcodec_open2(video.get(), codec, &settings);
  av_dict_free(&settings);
  if (result < 0) {
    error = options.encoder + ": " + ff::errorText(result);
    return false;
  }
  AVStream* videoStream = avformat_new_stream(output.context, nullptr);
  avcodec_parameters_from_context(videoStream->codecpar, video.get());
  videoStream->time_base = {1, options.fps * 256};
  videoStream->avg_frame_rate = video->framerate;

  struct Audio {
    AudioTrack track;
    ff::CodecPtr encoder;
    AVStream* stream = nullptr;
    int64_t next = 0;
  };
  std::vector<Audio> audio;
  for (const AudioTrack& track : options.audio) {
    Audio entry{track, ff::CodecPtr(avcodec_alloc_context3(avcodec_find_encoder(AV_CODEC_ID_AAC))), nullptr, 0};
    AVCodecContext* encoder = entry.encoder.get();
    encoder->sample_rate = track.sampleRate;
    encoder->sample_fmt = AV_SAMPLE_FMT_FLTP;
    encoder->bit_rate = 128000;
    encoder->time_base = {1, track.sampleRate};
    av_channel_layout_default(&encoder->ch_layout, track.channels);
    if (globalHeader)
      encoder->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(encoder, nullptr, nullptr) < 0) {
      error = "aac";
      return false;
    }
    entry.stream = avformat_new_stream(output.context, nullptr);
    avcodec_parameters_from_context(entry.stream->codecpar, encoder);
    entry.stream->time_base = encoder->time_base;
    if (!track.title.empty()) {
      av_dict_set(&entry.stream->metadata, "title", track.title.c_str(), 0);
      av_dict_set(&entry.stream->metadata, "handler_name", track.title.c_str(), 0);
    }
    audio.push_back(std::move(entry));
  }

  AVDictionary* muxer = nullptr;
  if (options.fragmented)
    av_dict_set(&muxer, "movflags", "frag_keyframe+empty_moov+default_base_moof", 0);
  if (avio_open(&output.context->pb, file.c_str(), AVIO_FLAG_WRITE) < 0 ||
      avformat_write_header(output.context, &muxer) < 0) {
    av_dict_free(&muxer);
    error = "could not write " + file;
    return false;
  }
  av_dict_free(&muxer);

  // AAC frames have a fixed length; only the last one may be short.
  const auto writeAudio = [&](Audio& entry, double until, bool last) {
    AVCodecContext* encoder = entry.encoder.get();
    const int64_t end = static_cast<int64_t>(std::llround(until * entry.track.sampleRate));
    while (last ? entry.next < end : entry.next + encoder->frame_size <= end) {
      ff::FramePtr frame = ff::makeFrame();
      frame->format = AV_SAMPLE_FMT_FLTP;
      frame->nb_samples = static_cast<int>(std::min<int64_t>(encoder->frame_size, end - entry.next));
      frame->sample_rate = entry.track.sampleRate;
      av_channel_layout_copy(&frame->ch_layout, &encoder->ch_layout);
      av_frame_get_buffer(frame.get(), 0);
      for (int i = 0; i < frame->nb_samples; i++) {
        const double t = static_cast<double>(entry.next + i) / entry.track.sampleRate;
        const bool on = entry.track.beepSec <= 0 || std::fmod(t, 1.0) < entry.track.beepSec;
        const float value =
            on ? static_cast<float>(entry.track.amplitude * std::sin(2 * kPi * entry.track.frequency * t)) : 0.0f;
        for (int channel = 0; channel < entry.track.channels; channel++)
          reinterpret_cast<float*>(frame->data[channel])[i] = value;
      }
      frame->pts = entry.next;
      entry.next += frame->nb_samples;
      avcodec_send_frame(encoder, frame.get());
      if (!drain(encoder, entry.stream, output.context))
        return false;
    }
    return true;
  };

  ff::SwsPtr toP010;
  for (int i = 0; i < options.frames; i++) {
    if (!options.dropped.contains(i)) {
      ff::FramePtr frame = ff::makeFrame();
      frame->format = options.tenBit ? AV_PIX_FMT_YUV420P10 : AV_PIX_FMT_YUV420P;
      frame->width = options.width;
      frame->height = options.height;
      frame->color_range = AVCOL_RANGE_MPEG;
      frame->colorspace = AVCOL_SPC_BT709;
      av_frame_get_buffer(frame.get(), 0);
      drawFrame(*frame, i, options.noise, options.tenBit);
      if (video->pix_fmt == AV_PIX_FMT_P010)
        frame = convertFrame(toP010, *frame, AV_PIX_FMT_P010, options.width, options.height, error);
      frame->pts = i;
      if (avcodec_send_frame(video.get(), frame.get()) < 0) {
        error = "encoding failed";
        return false;
      }
      if (!drain(video.get(), videoStream, output.context)) {
        error = "muxing failed";
        return false;
      }
    }
    for (Audio& entry : audio)
      writeAudio(entry, static_cast<double>(i + 1) / options.fps, i + 1 == options.frames);
  }
  avcodec_send_frame(video.get(), nullptr);
  drain(video.get(), videoStream, output.context);
  for (Audio& entry : audio) {
    avcodec_send_frame(entry.encoder.get(), nullptr);
    drain(entry.encoder.get(), entry.stream, output.context);
  }
  if (av_write_trailer(output.context) < 0) {
    error = "could not finish " + file;
    return false;
  }
  return true;
}

int frameNumber(const AVFrame& frame)
{
  std::string error;
  const ff::FramePtr software = toSystemMemory(frame, error);
  if (!software)
    return -1;
  const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(software->format));
  const int depth = format->comp[0].depth;
  const int shift = format->comp[0].shift;
  return readNumber(software->width, software->height, [&](int x, int y) {
    const uint8_t* row = software->data[0] + static_cast<ptrdiff_t>(y) * software->linesize[0];
    if (depth <= 8)
      return row[x] / 255.0;
    return (reinterpret_cast<const uint16_t*>(row)[x] >> shift) / static_cast<double>((1 << depth) - 1);
  });
}

int frameNumber(const Image& image)
{
  return readNumber(image.width, image.height, [&](int x, int y) {
    return image.bgra[static_cast<size_t>((y * image.width + x) * 4 + 1)] / 255.0;
  });
}

double meanLuma(const Image& image)
{
  double sum = 0;
  for (size_t i = 0; i + 3 < image.bgra.size(); i += 4)
    sum += 0.114 * image.bgra[i] + 0.587 * image.bgra[i + 1] + 0.299 * image.bgra[i + 2];
  return image.bgra.empty() ? 0 : sum / (static_cast<double>(image.bgra.size()) / 4);
}

std::vector<DecodedFrame> decodeVideo(const std::filesystem::path& path, int* errors)
{
  std::vector<DecodedFrame> frames;
  std::string error;
  ff::InputPtr input = ff::openInput(utf8(path), error);
  if (!input)
    return frames;
  const int index = ff::videoStreamIndex(input.get());
  if (index < 0)
    return frames;
  const AVStream* stream = input->streams[index];
  const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
  ff::CodecPtr decoder(avcodec_alloc_context3(codec));
  avcodec_parameters_to_context(decoder.get(), stream->codecpar);
  decoder->pkt_timebase = stream->time_base;
  decoder->err_recognition = AV_EF_CRCCHECK | AV_EF_BITSTREAM | AV_EF_BUFFER | AV_EF_EXPLODE;
  avcodec_open2(decoder.get(), codec, nullptr);
  ff::PacketPtr packet = ff::makePacket();
  ff::FramePtr frame = ff::makeFrame();
  const int64_t start = ff::startOffset(input.get(), stream);
  const auto receive = [&] {
    for (;;) {
      const int result = avcodec_receive_frame(decoder.get(), frame.get());
      if (result < 0) {
        if (errors && result != AVERROR(EAGAIN) && result != AVERROR_EOF)
          ++*errors;
        return;
      }
      if (errors && (frame->decode_error_flags || (frame->flags & AV_FRAME_FLAG_CORRUPT)))
        ++*errors;
      frames.push_back({static_cast<double>(frame->best_effort_timestamp - start) * av_q2d(stream->time_base),
                        frameNumber(*frame), (frame->flags & AV_FRAME_FLAG_KEY) != 0});
      av_frame_unref(frame.get());
    }
  };
  while (av_read_frame(input.get(), packet.get()) >= 0) {
    if (packet->stream_index == index) {
      if (avcodec_send_packet(decoder.get(), packet.get()) < 0 && errors)
        ++*errors;
      receive();
    }
    av_packet_unref(packet.get());
  }
  avcodec_send_packet(decoder.get(), nullptr);
  receive();
  return frames;
}

std::vector<float> decodeAudio(const std::filesystem::path& path, int audioIndex)
{
  MediaInfo info;
  std::string error;
  if (!probe(utf8(path), info, error) || audioIndex >= static_cast<int>(info.audio.size()))
    return {};
  AudioTrackPlan track;
  track.streamIndex = info.audio[static_cast<size_t>(audioIndex)].streamIndex;
  track.segments = {{0, 0, info.durationSec}};
  AudioMixer mixer;
  if (!mixer.open(utf8(path), {track}, error))
    return {};
  const int64_t frames = static_cast<int64_t>(info.durationSec * kAudioRate);
  std::vector<float> samples(static_cast<size_t>(frames) * 2);
  for (int64_t at = 0; at < frames; at += 4096)
    mixer.mix(at, static_cast<int>(std::min<int64_t>(4096, frames - at)), samples.data() + at * 2);
  return samples;
}

double rms(const std::vector<float>& stereo, double fromSec, double toSec)
{
  const size_t from = std::min(stereo.size(), static_cast<size_t>(fromSec * kAudioRate) * 2);
  const size_t to = std::min(stereo.size(), static_cast<size_t>(toSec * kAudioRate) * 2);
  double sum = 0;
  for (size_t i = from; i < to; i++)
    sum += static_cast<double>(stereo[i]) * stereo[i];
  return to > from ? std::sqrt(sum / static_cast<double>(to - from)) : 0;
}

double toneLevel(const std::vector<float>& stereo, double frequency, double fromSec, double toSec)
{
  const size_t from = std::min(stereo.size() / 2, static_cast<size_t>(fromSec * kAudioRate));
  const size_t to = std::min(stereo.size() / 2, static_cast<size_t>(toSec * kAudioRate));
  double real = 0, imaginary = 0;
  for (size_t i = from; i < to; i++) {
    const double phase = 2 * kPi * frequency * static_cast<double>(i) / kAudioRate;
    real += stereo[i * 2] * std::cos(phase);
    imaginary += stereo[i * 2] * std::sin(phase);
  }
  return to > from ? 2 * std::sqrt(real * real + imaginary * imaginary) / static_cast<double>(to - from) : 0;
}

} // namespace fixture

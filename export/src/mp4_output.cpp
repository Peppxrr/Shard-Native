#include "mp4_output.h"

#include <cstring>
#include <limits>

namespace shard::exporter {

void Mp4Output::Deleter::operator()(AVFormatContext* context) const
{
  avio_closep(&context->pb);
  avformat_free_context(context);
}

bool Mp4Output::open(const std::string& path, const AVCodecParameters& video, AVRational timeBase,
                     AVRational frameRate, AudioTrack* audio, const AVDictionary* metadata, std::string& error)
{
  AVFormatContext* raw = nullptr;
  // The temporary file has no video extension, so the format is named here.
  int result = avformat_alloc_output_context2(&raw, nullptr, "mp4", path.c_str());
  output_.reset(raw);
  if (result >= 0)
    result = avio_open(&raw->pb, path.c_str(), AVIO_FLAG_WRITE);
  if (result < 0) {
    error = "Could not create the output file: " + ff::errorText(result);
    return false;
  }
  for (const AVDictionaryEntry* entry = nullptr; (entry = av_dict_iterate(metadata, entry));) {
    const std::string key = entry->key;
    if (key != "major_brand" && key != "minor_version" && key != "compatible_brands" && key != "encoder")
      av_dict_set(&raw->metadata, entry->key, entry->value, 0);
  }
  audio_ = audio;
  videoTimeBase_ = timeBase;
  video_ = avformat_new_stream(raw, nullptr);
  if (!video_ || avcodec_parameters_copy(video_->codecpar, &video) < 0) {
    error = "Out of memory";
    return false;
  }
  // hvc1 is what Apple players accept; the default hev1 is not. Copied video
  // keeps the kind its parameter sets are stored for.
  const bool copiedHevc = video.codec_tag == MKTAG('h', 'e', 'v', '1') || video.codec_tag == MKTAG('h', 'v', 'c', '1');
  if (video.codec_id != AV_CODEC_ID_HEVC)
    video_->codecpar->codec_tag = 0;
  else if (!copiedHevc)
    video_->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
  video_->time_base = timeBase;
  video_->avg_frame_rate = frameRate;
  video_->disposition = AV_DISPOSITION_DEFAULT;
  if (audio) {
    sound_ = avformat_new_stream(raw, nullptr);
    if (!sound_ || avcodec_parameters_from_context(sound_->codecpar, audio->encoder()) < 0) {
      error = "Out of memory";
      return false;
    }
    sound_->time_base = audio->encoder()->time_base;
    sound_->disposition = AV_DISPOSITION_DEFAULT;
    av_dict_set(&sound_->metadata, "title", "Audio Mix", 0);
  }
  AVDictionary* options = nullptr;
  av_dict_set(&options, "movflags", "+faststart", 0);
  result = avformat_write_header(raw, &options);
  av_dict_free(&options);
  if (result < 0)
    error = "Could not start the output file: " + ff::errorText(result);
  return result >= 0;
}

bool Mp4Output::writeAudio(double untilSec, std::string& error)
{
  while (audio_) {
    const AVPacket* packet = audio_->packet(nextAudio_);
    if (!packet) {
      error = audio_->error();
      return error.empty();
    }
    if (static_cast<double>(packet->pts) * av_q2d(audio_->encoder()->time_base) > untilSec)
      return true;
    nextAudio_++;
    const ff::PacketPtr copy(av_packet_clone(packet));
    copy->stream_index = sound_->index;
    av_packet_rescale_ts(copy.get(), audio_->encoder()->time_base, sound_->time_base);
    bytes_ += copy->size;
    if (const int result = av_write_frame(output_.get(), copy.get()); result < 0) {
      error = "Could not write the output file: " + ff::errorText(result);
      return false;
    }
  }
  return true;
}

bool Mp4Output::writeVideo(AVPacket& packet, std::string& error)
{
  if (!writeAudio(static_cast<double>(packet.dts) * av_q2d(videoTimeBase_), error))
    return false;
  packet.stream_index = video_->index;
  av_packet_rescale_ts(&packet, videoTimeBase_, video_->time_base);
  bytes_ += packet.size;
  videoPackets_++;
  const int result = av_write_frame(output_.get(), &packet);
  if (result < 0)
    error = "Could not write the output file: " + ff::errorText(result);
  return result >= 0;
}

bool Mp4Output::finish(std::string& error)
{
  if (!writeAudio(std::numeric_limits<double>::infinity(), error))
    return false;
  int result = av_write_trailer(output_.get());
  const int closed = avio_closep(&output_->pb);
  if (result >= 0)
    result = closed;
  if (result < 0)
    error = "Could not finish the output file: " + ff::errorText(result);
  return result >= 0;
}

} // namespace shard::exporter

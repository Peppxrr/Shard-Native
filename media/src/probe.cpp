#include "ff.h"

#include "shard/media/types.h"

#include <algorithm>
#include <cctype>

namespace shard::media {

namespace {

std::string trimmed(const AVDictionary* tags, const char* key)
{
  const AVDictionaryEntry* entry = av_dict_get(tags, key, nullptr, 0);
  std::string text = entry ? entry->value : "";
  const auto space = [](unsigned char c) { return std::isspace(c) != 0; };
  while (!text.empty() && space(static_cast<unsigned char>(text.back())))
    text.pop_back();
  size_t first = 0;
  while (first < text.size() && space(static_cast<unsigned char>(text[first])))
    first++;
  return text.substr(first);
}

std::string lower(std::string text)
{
  for (char& c : text)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// Recorders store a track's name in different tags. Muxers also write handler
// names that say nothing ("SoundHandler").
std::string trackName(const AVDictionary* tags)
{
  for (const char* key : {"title", "name"}) {
    if (std::string text = trimmed(tags, key); !text.empty())
      return text;
  }
  const std::string handler = trimmed(tags, "handler_name");
  const std::string lowered = lower(handler);
  return lowered == "soundhandler" || lowered == "audiohandler" ? "" : handler;
}

} // namespace

bool probe(const std::string& path, MediaInfo& info, std::string& error)
{
  const ff::InputPtr input = ff::openInput(path, error);
  if (!input)
    return false;
  info = {};
  info.durationSec = ff::durationSeconds(input.get());
  info.sizeBytes = input->pb ? std::max<int64_t>(0, avio_size(input->pb)) : 0;
  info.container = input->iformat ? input->iformat->name : "";

  if (const int index = ff::videoStreamIndex(input.get()); index >= 0) {
    const AVStream* stream = input->streams[index];
    const AVCodecParameters* codec = stream->codecpar;
    VideoStreamDesc video;
    video.streamIndex = index;
    video.codec = avcodec_get_name(codec->codec_id);
    video.width = codec->width;
    video.height = codec->height;
    video.fps = av_q2d(ff::frameRate(input.get(), stream));
    const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(codec->format));
    video.tenBit = format && format->comp[0].depth > 8;
    video.hdr = codec->color_trc == AVCOL_TRC_SMPTE2084 || codec->color_trc == AVCOL_TRC_ARIB_STD_B67;
    video.bitrate = codec->bit_rate;
    info.video = video;
  }
  int audioIndex = 0;
  for (unsigned i = 0; i < input->nb_streams; i++) {
    const AVStream* stream = input->streams[i];
    if (stream->codecpar->codec_type != AVMEDIA_TYPE_AUDIO)
      continue;
    AudioStreamDesc audio;
    audio.streamIndex = static_cast<int>(i);
    audio.audioIndex = audioIndex++;
    audio.codec = avcodec_get_name(stream->codecpar->codec_id);
    audio.name = trackName(stream->metadata);
    audio.channels = stream->codecpar->ch_layout.nb_channels;
    audio.sampleRate = stream->codecpar->sample_rate;
    info.audio.push_back(std::move(audio));
  }
  if (!info.video && info.audio.empty()) {
    error = "The file has no video or audio";
    return false;
  }
  return true;
}

} // namespace shard::media

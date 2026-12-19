#include "ff.h"

#include "shard/media/log.h"

#include <algorithm>
#include <cstdarg>
#include <functional>
#include <mutex>

namespace shard::media {

namespace {

std::mutex sinkMutex;
std::function<void(const std::string&)> sink;

// FFmpeg reports recoverable stream damage at error level for every packet, so
// only whole lines at that level are forwarded and nothing below it.
void forwardAvLog(void* source, int level, const char* format, va_list args)
{
  if (level > AV_LOG_ERROR)
    return;
  char line[1024];
  static thread_local int printPrefix = 1;
  av_log_format_line2(source, level, format, args, line, sizeof line, &printPrefix);
  std::string text = line;
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
    text.pop_back();
  if (!text.empty())
    ff::log("[ffmpeg] " + text);
}

} // namespace

void setLogSink(std::function<void(const std::string&)> next)
{
  ff::init();
  std::lock_guard lock(sinkMutex);
  sink = std::move(next);
}

namespace ff {

void init()
{
  static std::once_flag once;
  std::call_once(once, [] { av_log_set_callback(forwardAvLog); });
}

void log(const std::string& line)
{
  std::function<void(const std::string&)> target;
  {
    std::lock_guard lock(sinkMutex);
    target = sink;
  }
  if (target)
    target(line);
}

std::string errorText(int code)
{
  char text[AV_ERROR_MAX_STRING_SIZE] = {};
  av_strerror(code, text, sizeof text);
  return text;
}

InputPtr openInput(const std::string& path, std::string& error, bool audioOnly)
{
  init();
  AVFormatContext* raw = nullptr;
  int result = avformat_open_input(&raw, path.c_str(), nullptr, nullptr);
  if (result < 0) {
    error = "Could not open the file: " + errorText(result);
    return nullptr;
  }
  InputPtr input(raw);
  // Audio readers only need what the header of a container already says.
  // Analysing the video as well would cost more than the whole audio decode.
  const bool describedByHeader =
      audioOnly && raw->nb_streams && std::all_of(raw->streams, raw->streams + raw->nb_streams, [](const AVStream* stream) {
        const AVCodecParameters* codec = stream->codecpar;
        return codec->codec_type != AVMEDIA_TYPE_AUDIO || (codec->sample_rate > 0 && codec->ch_layout.nb_channels > 0);
      });
  if (!describedByHeader) {
    result = avformat_find_stream_info(raw, nullptr);
    if (result < 0) {
      error = "Could not read the file: " + errorText(result);
      return nullptr;
    }
  }
  return input;
}

int videoStreamIndex(const AVFormatContext* input)
{
  for (unsigned i = 0; i < input->nb_streams; i++) {
    const AVStream* stream = input->streams[i];
    if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !(stream->disposition & AV_DISPOSITION_ATTACHED_PIC))
      return static_cast<int>(i);
  }
  return -1;
}

double durationSeconds(const AVFormatContext* input)
{
  if (input->duration != AV_NOPTS_VALUE && input->duration > 0)
    return static_cast<double>(input->duration) / AV_TIME_BASE;
  double longest = 0;
  for (unsigned i = 0; i < input->nb_streams; i++) {
    const AVStream* stream = input->streams[i];
    if (stream->duration != AV_NOPTS_VALUE)
      longest = std::max(longest, static_cast<double>(stream->duration) * av_q2d(stream->time_base));
  }
  return longest;
}

AVRational frameRate(const AVFormatContext* input, const AVStream* stream)
{
  const AVRational average = stream->avg_frame_rate;
  const AVRational nominal = stream->r_frame_rate;
  const double averageFps = average.num > 0 && average.den > 0 ? av_q2d(average) : 0;
  const double nominalFps = nominal.num > 0 && nominal.den > 0 ? av_q2d(nominal) : 0;
  // A stream with irregular timestamps can report its timebase as the nominal
  // rate (1000 or 90000 fps). Fall back to the average there.
  if (nominalFps >= 1 && nominalFps <= 480 && (averageFps <= 0 || nominalFps < averageFps * 3))
    return nominal;
  if (averageFps > 0)
    return average;
  const AVRational guess = av_guess_frame_rate(const_cast<AVFormatContext*>(input), const_cast<AVStream*>(stream), nullptr);
  return guess.num > 0 && guess.den > 0 ? guess : AVRational{30, 1};
}

} // namespace ff
} // namespace shard::media

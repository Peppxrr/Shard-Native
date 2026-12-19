// Playing files back, the fake packet source and test bookkeeping.
#include "codec_fixture.h"

#include "record/media_file.h"
#include "replay/bitstream.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <thread>

namespace shard::fixture {

namespace {

int readTick(const AVFrame* frame)
{
  int tick = 0;
  for (int bit = 0; bit < 16; ++bit) {
    const auto mean = [&](int row) {
      int sum = 0;
      for (int y = 4; y < 12; ++y)
        for (int x = 4; x < 12; ++x)
          sum += frame->data[0][static_cast<ptrdiff_t>(row * kBlock + y) * frame->linesize[0] + bit * kBlock + x];
      return sum / 64;
    };
    const int plain = mean(0);
    const int inverted = mean(1);
    if (std::abs(plain - inverted) < 60)
      return -1; // damaged picture
    if (plain > inverted)
      tick |= 1 << bit;
  }
  return tick;
}

} // namespace

DecodedFile decodeFile(const std::string& path)
{
  DecodedFile out;
  AVFormatContext* raw = nullptr;
  require(avformat_open_input(&raw, path.c_str(), nullptr, nullptr) >= 0, "cannot open " + path);
  Ptr<AVFormatContext> input(raw);
  require(avformat_find_stream_info(input.get(), nullptr) >= 0, "cannot probe " + path);

  std::vector<Ptr<AVCodecContext>> decoders(input->nb_streams);
  std::vector<int> trackOf(input->nb_streams, -1);
  for (unsigned i = 0; i < input->nb_streams; ++i) {
    const AVStream* stream = input->streams[i];
    const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
    require(codec, "no decoder");
    decoders[i].reset(avcodec_alloc_context3(codec));
    avcodec_parameters_to_context(decoders[i].get(), stream->codecpar);
    decoders[i]->pkt_timebase = stream->time_base;
    decoders[i]->thread_count = 1;
    require(avcodec_open2(decoders[i].get(), codec, nullptr) >= 0, "cannot open decoder");
    const double seconds = static_cast<double>(stream->duration) * av_q2d(stream->time_base);
    if (stream->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      const auto* p = stream->codecpar;
      char tag[AV_FOURCC_MAX_STRING_SIZE];
      out.videoTag = av_fourcc_make_string(tag, p->codec_tag);
      out.rec709Limited = p->color_primaries == AVCOL_PRI_BT709 && p->color_trc == AVCOL_TRC_BT709 &&
                          p->color_space == AVCOL_SPC_BT709 && p->color_range == AVCOL_RANGE_MPEG;
      out.videoSeconds = seconds;
    } else {
      trackOf[i] = static_cast<int>(out.audio.size());
      DecodedTrack track;
      // libavformat reads a track title back as "name".
      for (const char* key : {"title", "name"})
        if (const auto* title = av_dict_get(stream->metadata, key, nullptr, 0); title && track.title.empty())
          track.title = title->value;
      out.audio.push_back(std::move(track));
      out.audioSeconds.push_back(seconds);
    }
  }

  Ptr<AVPacket> packet(av_packet_alloc());
  Ptr<AVFrame> frame(av_frame_alloc());
  const auto receive = [&](unsigned index) {
    const double base = av_q2d(input->streams[index]->time_base);
    for (;;) {
      const int result = avcodec_receive_frame(decoders[index].get(), frame.get());
      if (result < 0) {
        if (result != AVERROR(EAGAIN) && result != AVERROR_EOF)
          ++out.decodeErrors;
        return;
      }
      const double time = static_cast<double>(frame->pts) * base;
      if (trackOf[index] < 0) {
        if ((frame->flags & AV_FRAME_FLAG_CORRUPT) || frame->decode_error_flags)
          ++out.decodeErrors;
        out.video.push_back({time, readTick(frame.get())});
      } else {
        auto& samples = out.audio[static_cast<size_t>(trackOf[index])].samples;
        const auto start = static_cast<int64_t>(std::llround(time * kRate));
        for (int i = 0; i < frame->nb_samples; ++i) {
          const int64_t position = start + i;
          if (position < 0)
            continue;
          if (static_cast<size_t>(position) >= samples.size())
            samples.resize(static_cast<size_t>(position) + 1);
          samples[static_cast<size_t>(position)] = reinterpret_cast<const float*>(frame->data[0])[i];
        }
      }
      av_frame_unref(frame.get());
    }
  };
  while (av_read_frame(input.get(), packet.get()) >= 0) {
    const auto index = static_cast<unsigned>(packet->stream_index);
    if (avcodec_send_packet(decoders[index].get(), packet.get()) < 0)
      ++out.decodeErrors;
    av_packet_unref(packet.get());
    receive(index);
  }
  for (unsigned i = 0; i < input->nb_streams; ++i) {
    avcodec_send_packet(decoders[i].get(), nullptr);
    receive(i);
  }

  for (auto& track : out.audio) {
    int64_t soundAt = -kRate;
    const auto& samples = track.samples;
    for (size_t i = 0; i < samples.size(); ++i) {
      if (std::fabs(samples[i]) < 0.2f)
        continue;
      // A beep that is already running at zero has no onset in this file, and
      // the first AAC packet only fades in without its predecessor.
      if (static_cast<int64_t>(i) - soundAt > kRate / 2 && i > 3072)
        track.beeps.push_back(static_cast<double>(i) / kRate);
      soundAt = static_cast<int64_t>(i);
    }
  }
  return out;
}

std::vector<std::string> topLevelBoxes(const std::string& path)
{
  std::vector<std::string> types;
  std::ifstream in(pathFromUtf8(path), std::ios::binary);
  for (uint64_t at = 0;;) {
    unsigned char header[16];
    in.seekg(static_cast<std::streamoff>(at));
    if (!in.read(reinterpret_cast<char*>(header), 8))
      break;
    uint64_t size = 0;
    for (int i = 0; i < 4; ++i)
      size = size << 8 | header[i];
    types.emplace_back(reinterpret_cast<char*>(header) + 4, 4);
    if (size == 1 && in.read(reinterpret_cast<char*>(header), 8)) {
      size = 0;
      for (int i = 0; i < 8; ++i)
        size = size << 8 | header[i];
    }
    if (size < 8)
      break;
    at += size;
  }
  return types;
}

// ---------------------------------------------------------------- source ----

bool FakeSource::attach(PacketSink& sink, MediaFormat& format, std::string& error)
{
  ++attaches;
  if (refuse.load()) {
    error = "refused by the test";
    return false;
  }
  std::unique_lock lock(mutex_);
  failed_.store(false);
  format = format_;
  sinks_.push_back({&sink, std::make_shared<std::atomic<bool>>(false)});
  return true;
}

void FakeSource::detach(PacketSink& sink)
{
  std::unique_lock lock(mutex_);
  std::erase_if(sinks_, [&](const Entry& entry) { return entry.sink == &sink; });
}

void FakeSource::deliver(const EncodedPacket& packet)
{
  std::shared_lock lock(mutex_);
  for (auto& entry : sinks_) {
    if (packet.kind == EncodedPacket::Kind::Video && !entry.started->load()) {
      if (!bitstream::isEntryPoint(format_.video.codec, packet))
        continue;
      entry.started->store(true);
    }
    entry.sink->onPacket(packet);
  }
  (packet.kind == EncodedPacket::Kind::Video ? videoDeliveredUs_ : audioDeliveredUs_).store(packet.dtsUs);
}

bool FakeSource::waitDelivered(int64_t mediaUs, int timeoutMs)
{
  {
    std::lock_guard lock(waitsMutex_);
    waits_.push_back({mediaUs, timeoutMs, std::this_thread::get_id(), sinks()});
  }
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  while (!failed_.load() && sinks()) {
    if (videoDeliveredUs_.load() >= mediaUs && (format_.audio.empty() || audioDeliveredUs_.load() >= mediaUs))
      return true;
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return !failed_.load();
}

std::vector<FakeSource::Wait> FakeSource::waits() const
{
  std::lock_guard lock(waitsMutex_);
  return waits_;
}

void FakeSource::fail(const std::string& message)
{
  failed_.store(true);
  std::shared_lock lock(mutex_);
  for (auto& entry : sinks_)
    entry.sink->onSessionFailed(message);
}

size_t FakeSource::sinks() const
{
  std::shared_lock lock(mutex_);
  return sinks_.size();
}

// ---------------------------------------------------------------- events ----

EventLog::EventLog()
{
  events_.sinkCtx = this;
  events_.sink = [](void* context, const char* type, const nlohmann::json& params) {
    auto* self = static_cast<EventLog*>(context);
    {
      std::lock_guard<std::mutex> lock(self->mutex_);
      self->entries_.push_back({type, params});
    }
    self->changed_.notify_all();
  };
}

std::vector<EventLog::Entry> EventLog::entries() const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_;
}

size_t EventLog::count(const std::string& type) const
{
  std::lock_guard<std::mutex> lock(mutex_);
  return static_cast<size_t>(
      std::count_if(entries_.begin(), entries_.end(), [&](const Entry& entry) { return entry.type == type; }));
}

nlohmann::json EventLog::wait(const std::string& type, size_t n, int timeoutMs)
{
  std::unique_lock<std::mutex> lock(mutex_);
  const auto find = [&]() -> const Entry* {
    size_t seen = 0;
    for (const auto& entry : entries_)
      if (entry.type == type && seen++ == n)
        return &entry;
    return nullptr;
  };
  changed_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return find() != nullptr; });
  const Entry* entry = find();
  return entry ? entry->params : nlohmann::json();
}

nlohmann::json FakeLag::lagJson(int64_t start, int64_t end) const
{
  std::lock_guard<std::mutex> lock(mutex);
  startUs = start;
  endUs = end;
  return answer;
}

// ---------------------------------------------------------- temp, checks ----

TempDir::TempDir(const std::string& name)
{
  std::random_device random;
  path_ = std::filesystem::temp_directory_path() / ("shard-" + name + "-" + std::to_string(random()));
  std::filesystem::create_directories(path_);
}

TempDir::~TempDir()
{
  std::error_code ec;
  if (!std::getenv("SHARD_KEEP_TEST_FILES")) // to inspect results with other tools
    std::filesystem::remove_all(path_, ec);
}

std::string TempDir::path() const
{
  return pathToUtf8(path_);
}

size_t TempDir::files() const
{
  size_t count = 0;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(path_))
    count += entry.is_regular_file();
  return count;
}

namespace {
std::atomic<int> checks{0};
std::atomic<int> failures{0};
} // namespace

void check(bool condition, const char* text, const char* file, int line)
{
  ++checks;
  if (condition)
    return;
  ++failures;
  std::printf("FAIL %s:%d: %s\n", std::filesystem::path(file).filename().string().c_str(), line, text);
  std::fflush(stdout);
}

void section(const std::string& name)
{
  std::printf("-- %s\n", name.c_str());
  std::fflush(stdout);
}

int finish()
{
  std::printf("%d checks, %d failures\n", checks.load(), failures.load());
  return failures.load() ? 1 : 0;
}

} // namespace shard::fixture

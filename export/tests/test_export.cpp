// Whole exports of generated clips: which source picture ends up in which
// output picture, sound against picture, sizes, cancelling and clean-up.
#include "encoders.h"
#include "export_job.h"
#include "fixture.h"
#include "h264_units.h"
#include "hw_device.h"
#include "pixels.h"
#include "shard/export/protocol.h"
#include "shard/media/log.h"
#include "splice.h"
#include "test_util.h"
#include "video_reader.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>

using namespace shard;
using namespace shard::exporter;
using fixture::utf8;

namespace {

std::filesystem::path makeClip(const shardtest::TempDir& dir, const std::string& name, const fixture::Options& options)
{
  const auto path = dir.path / name;
  std::string error;
  if (!fixture::writeClip(path, options, error))
    shardtest::reportFailure(__FILE__, __LINE__, name + ": " + error);
  return path;
}

ExportJob jobFor(const shardtest::TempDir& dir, const std::filesystem::path& input,
                 const std::vector<media::Segment>& segments, const std::string& method)
{
  static int count = 0;
  ExportJob job;
  job.id = "test-" + std::to_string(++count);
  job.input = utf8(input);
  job.outputDir = utf8(dir.path / "out");
  job.method = method;
  job.settings.targetMb = 100;
  media::MediaInfo info;
  std::string error;
  CHECK(media::probe(job.input, info, error));
  job.plan = media::TimelinePlan::wholeFile(info);
  if (!segments.empty()) {
    job.plan.video = segments;
    for (media::AudioTrackPlan& track : job.plan.audio)
      track.segments = segments;
  }
  return job;
}

struct Run {
  ExportOutcome outcome;
  std::vector<ExportUpdate> updates;
};

Run run(const ExportJob& job, const std::function<bool(const ExportUpdate&)>& cancelWhen = {})
{
  Run result;
  std::atomic<bool> cancelled{false};
  JobEvents events;
  events.update = [&](const ExportUpdate& update) {
    result.updates.push_back(update);
    if (cancelWhen && cancelWhen(update))
      cancelled = true;
  };
  events.cancelled = [&] { return cancelled.load(); };
  result.outcome = runExport(job, events);
  // Progress only moves forward within a phase of an attempt.
  for (size_t i = 1; i < result.updates.size(); i++) {
    const ExportUpdate& a = result.updates[i - 1];
    const ExportUpdate& b = result.updates[i];
    if (a.attempt == b.attempt && a.phase == b.phase)
      CHECK(b.percent >= a.percent);
    CHECK(b.attempt >= a.attempt);
    CHECK(b.percent >= 0 && b.percent <= 100);
  }
  return result;
}

int filesIn(const std::filesystem::path& directory)
{
  int count = 0;
  std::error_code ignored;
  for ([[maybe_unused]] const auto& entry : std::filesystem::directory_iterator(directory, ignored))
    count++;
  return count;
}

// Source picture at an output second, following the frame grid; -1 in gaps.
int expectedAt(const std::vector<media::Segment>& segments, double at, const fixture::Options& options)
{
  for (const media::Segment& segment : segments) {
    const double end = segment.timelineStart + segment.sourceEnd - segment.sourceStart;
    if (at < segment.timelineStart - 1e-6 || at >= end - 1e-6)
      continue;
    const int first = static_cast<int>(std::floor(segment.sourceStart * options.fps + 0.1));
    int number = first + static_cast<int>(std::llround((at - segment.timelineStart) * options.fps));
    number = std::min(number, options.frames - 1);
    while (number > 0 && options.dropped.contains(number))
      number--;
    return number;
  }
  return -1;
}

void checkPictures(const std::filesystem::path& path, const std::vector<media::Segment>& segments,
                   const fixture::Options& options, bool constantRate, const std::string& what)
{
  int errors = 0;
  const auto frames = fixture::decodeVideo(path, &errors);
  CHECK_EQ(errors, 0);
  double length = 0;
  for (const media::Segment& segment : segments)
    length = std::max(length, segment.timelineStart + segment.sourceEnd - segment.sourceStart);
  int wrong = 0;
  for (size_t i = 0; i < frames.size(); i++) {
    if (constantRate)
      CHECK(std::abs(frames[i].seconds - static_cast<double>(i) / options.fps) < 0.001);
    const int expected = expectedAt(segments, frames[i].seconds, options);
    if (frames[i].number != expected && wrong++ < 3)
      shardtest::reportFailure(__FILE__, __LINE__,
                               what + ": picture " + std::to_string(i) + " at " + std::to_string(frames[i].seconds) +
                                   " s is " + std::to_string(frames[i].number) + ", expected " +
                                   std::to_string(expected));
  }
  CHECK_EQ(wrong, 0);
  if (constantRate)
    CHECK_EQ(static_cast<long long>(frames.size()), std::llround(length * options.fps));
}

double onset(const std::vector<float>& sound, double fromSec)
{
  for (size_t i = static_cast<size_t>(fromSec * 48000) * 2; i < sound.size(); i += 2) {
    if (std::abs(sound[i]) > 0.08f)
      return static_cast<double>(i / 2) / 48000;
  }
  return -1;
}

void testParts()
{
  CHECK((pickResolution("720p", {3440, 1440}) == Size{1720, 720}));
  CHECK((pickResolution("1080p", {2560, 1600}) == Size{1728, 1080}));
  CHECK((pickResolution("720p", {1280, 960}) == Size{960, 720}));
  CHECK((pickResolution("source", {1366, 768}) == Size{1366, 768}));
  CHECK((pickResolution("1080p", {800, 600}) == Size{800, 600}));
  CHECK((pickResolution("source", {1367, 767}) == Size{1366, 766}));
  CHECK((pickResolution("auto", {1920, 1080}) == Size{1920, 1080}));

  ExportJob job;
  job.id = "a-1_B";
  job.input = "E:\\Clips\\\xc3\x9c \"quoted\".mp4";
  job.outputDir = "/tmp/out";
  job.settings = {7.5, "hevc_amf", "480p"};
  job.method = "gpu";
  job.plan.video = {{0, 1.25, 2}, {1, 0, 0.5}};
  media::AudioTrackPlan track;
  track.streamIndex = 2;
  track.name = "Mic";
  track.included = false;
  track.muted = true;
  track.volume = 1.5;
  track.segments = {{0.25, 0, 3}};
  job.plan.audio = {track};
  const ExportJob back = jobFromJson(toJson(job));
  CHECK_EQ(back.id, job.id);
  CHECK_EQ(back.input, job.input);
  CHECK_EQ(back.outputDir, job.outputDir);
  CHECK_EQ(back.method, job.method);
  CHECK(back.plan == job.plan);
  CHECK_EQ(back.settings.targetMb, 7.5);
  CHECK_EQ(back.settings.encoder, std::string("hevc_amf"));
  CHECK_EQ(back.settings.resolution, std::string("480p"));
  CHECK(toJson(job).find('\n') == std::string::npos);
  CHECK_THROWS_MSG(jobFromJson("hello"), "not a JSON object");
  CHECK_THROWS_MSG(jobFromJson("{\"type\":\"export\",\"protocol\":99}"), "protocol 99");
  job.id = "../evil";
  CHECK_THROWS_MSG(jobFromJson(toJson(job)), "id");

  ExportUpdate update;
  update.phase = "Encoding \xc2\xb7 retry 2";
  update.percent = 41.5;
  update.etaSec = 3.25;
  update.attempt = 2;
  WorkerMessage message = messageFromJson(toJson(update));
  CHECK(message.type == WorkerMessage::Type::Update);
  CHECK_EQ(message.update.phase, update.phase);
  CHECK_EQ(message.update.percent, 41.5);
  CHECK_EQ(message.update.etaSec.value_or(0), 3.25);
  CHECK_EQ(message.update.attempt, 2);
  ExportOutcome outcome;
  outcome.ok = true;
  outcome.path = "x.mp4";
  outcome.sizeMb = 9.5;
  outcome.method = "smart";
  outcome.fallbacks = {"gpu: no"};
  message = messageFromJson(toJson(outcome));
  CHECK(message.type == WorkerMessage::Type::Outcome);
  CHECK(message.outcome.ok && message.outcome.path == "x.mp4" && message.outcome.method == "smart");
  CHECK_EQ(message.outcome.fallbacks.size(), size_t(1));
  CHECK(messageFromJson("{\"type\":\"future\"}").type == WorkerMessage::Type::Other);

  // Ids in parameter sets: ue(v) codes for 0, 1 and 5.
  const uint8_t sps0[] = {0x67, 100, 0, 42, 0xac};
  const uint8_t sps1[] = {0x67, 100, 0, 42, 0x4c};
  const uint8_t pps5[] = {0x68, 0x30};
  CHECK_EQ(h264::parameterSetId(sps0), 0);
  CHECK_EQ(h264::parameterSetId(sps1), 1);
  CHECK_EQ(h264::parameterSetId(pps5), 5);
  const uint8_t annexB[] = {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 0, 1, 0x65, 9};
  const auto units = h264::splitAnnexB(annexB);
  CHECK_EQ(units.size(), size_t(3));
  CHECK(units.size() == 3 && units[0].size() == 3 && units[1].size() == 2 && units[2].size() == 2);
  std::vector<uint8_t> prefixed;
  for (const auto unit : units)
    h264::appendUnit(prefixed, unit);
  CHECK_EQ(h264::splitLengthPrefixed(prefixed).size(), size_t(3));
  prefixed.pop_back();
  CHECK(h264::splitLengthPrefixed(prefixed).empty());
}

// The same edit through every way of encoding must give the same pictures.
void testRendering(const shardtest::TempDir& dir)
{
  fixture::Options options;
  options.width = 1280;
  options.height = 720;
  options.frames = 300;
  options.gop = 90;
  options.dropped = {130, 131, 132};
  options.audio = {{"Mix", 440, 0.5, 0.1}, {"Voice", 1000, 0.2, 0}};
  const auto path = makeClip(dir, "Source \xc3\xbc.mp4", options);
  // Two cuts off the keyframes, one in the middle of a frame, and a gap.
  const std::vector<media::Segment> segments{{0, 2 - 0.2, 2.5}, {1, 0.508, 1.2}, {1.692, 3, 3.5}};
  const bool gpu = !media::hw::adapters().empty() && encoderWorks(automaticEncoders().front()) &&
                   findEncoder(automaticEncoders().front())->hardware;
  struct Way {
    std::string method, encoder, resolution;
  };
  std::vector<Way> ways{{"software", "libx264", "source"}, {"software", "libx264", "360p"},
                        {"software", "libx265", "360p"},   {"software", "libsvtav1", "360p"}};
  if (gpu) {
    const std::string vendor = automaticEncoders().front().substr(4); // "_nvenc"
    ways.insert(ways.end(), {{"gpu", "auto", "source"}, {"gpu", "auto", "480p"}, {"hwdecode", "auto", "source"},
                             {"hwdecode", "auto", "480p"}, {"hwdecode", "libx264", "source"}, {"auto", "auto", "360p"}});
    for (const std::string codec : {"hevc", "av1"}) {
      if (encoderWorks(codec + vendor))
        ways.push_back({"gpu", codec + vendor, "480p"});
    }
  } else {
    std::printf("no hardware encoder here\n");
  }
  for (const Way& way : ways) {
    ExportJob job = jobFor(dir, path, segments, way.method);
    job.plan.audio[1].included = true;
    job.plan.audio[1].volume = 0.5;
    job.settings.encoder = way.encoder;
    job.settings.resolution = way.resolution;
    const std::string what = way.method + " " + way.encoder + " " + way.resolution;
    const Run done = run(job);
    const ExportOutcome& outcome = done.outcome;
    if (!outcome.ok) {
      shardtest::reportFailure(__FILE__, __LINE__, what + ": " + outcome.error);
      continue;
    }
    std::printf("%-28s %-8s %-10s %4dx%-4d %.2f MB in %.2f s\n", what.c_str(), outcome.method.c_str(),
                outcome.encoder.c_str(), outcome.width, outcome.height, outcome.sizeMb, outcome.tookSec);
    CHECK(outcome.fallbacks.empty());
    const auto output = media::pathFromUtf8(outcome.path);
    media::MediaInfo info;
    std::string error;
    CHECK(media::probe(outcome.path, info, error));
    CHECK(std::abs(info.durationSec - 2.192) < 0.03);
    CHECK(info.video && info.video->width == outcome.width && std::abs(info.video->fps - 60) < 0.01);
    CHECK_EQ(info.audio.size(), size_t(1));
    CHECK_EQ(info.audio[0].channels, 2);
    CHECK_EQ(info.audio[0].codec, std::string("aac"));
    CHECK_EQ(done.updates.back().percent, 100.0);
    CHECK(done.updates.front().phase == "Preparing export");
    checkPictures(output, segments, options, true, what);
    // Sound: a beep begins with source second 2, 0.2 s into the first segment,
    // and with source second 3 at the start of the last one.
    const std::vector<float> sound = fixture::decodeAudio(output);
    CHECK(std::abs(static_cast<double>(sound.size() / 2) / 48000 - 2.192) < 0.03);
    CHECK(std::abs(fixture::toneLevel(sound, 1000, 0.35, 0.65) - 0.1) < 0.02);
    CHECK(fixture::rms(sound, 0.75, 0.95) < 0.002);
    CHECK(std::abs(fixture::toneLevel(sound, 440, 0.21, 0.29) - 0.5) < 0.06);
    CHECK(fixture::toneLevel(sound, 440, 0.1, 0.18) < 0.02);
    CHECK(std::abs(fixture::toneLevel(sound, 440, 1.70, 1.78) - 0.5) < 0.06);
    CHECK(fixture::toneLevel(sound, 440, 1.61, 1.68) < 0.03);
  }
}

int64_t bytesOfVideo(const std::filesystem::path& path, std::vector<std::vector<uint8_t>>* packets = nullptr)
{
  std::string error;
  const ff::InputPtr input = ff::openInput(utf8(path), error);
  const int index = ff::videoStreamIndex(input.get());
  const ff::PacketPtr packet = ff::makePacket();
  int64_t bytes = 0;
  while (av_read_frame(input.get(), packet.get()) >= 0) {
    if (packet->stream_index == index) {
      bytes += packet->size;
      if (packets)
        packets->emplace_back(packet->data, packet->data + packet->size);
    }
    av_packet_unref(packet.get());
  }
  return bytes;
}

void testSplicing(const shardtest::TempDir& dir)
{
  std::vector<std::pair<std::string, fixture::Options>> sources;
  fixture::Options options;
  options.width = 640;
  options.height = 360;
  options.frames = 600;
  options.gop = 60;
  options.bframes = 2;
  options.bitrateKbps = 8000;
  options.noise = true;
  options.audio = {{"Mix", 440, 0.5, 0.1}};
  sources.push_back({"x264", options});
  fixture::Options dropped = options;
  dropped.bframes = 0;
  dropped.dropped = {75, 76, 200, 301, 302, 303, 304};
  sources.push_back({"x264 with dropped frames", dropped});
  if (encoderWorks("h264_nvenc")) {
    fixture::Options nvenc = options;
    nvenc.encoder = "h264_nvenc";
    sources.push_back({"nvenc", nvenc});
  }
  for (const auto& [name, source] : sources) {
    const auto path = makeClip(dir, "splice.mp4", source);
    // The whole file: a copy, packet by packet.
    Run done = run(jobFor(dir, path, {}, "auto"));
    CHECK(done.outcome.ok);
    CHECK_EQ(done.outcome.method, std::string("copy"));
    std::vector<std::vector<uint8_t>> before, after;
    bytesOfVideo(path, &before);
    bytesOfVideo(media::pathFromUtf8(done.outcome.path), &after);
    CHECK(before == after);

    const std::vector<std::vector<media::Segment>> edits{
        {{0, 2, 6}},                                   // on keyframes, unless frames are missing
        {{0, 1.55, 8.42}},                             // a plain trim
        {{0, 0.5, 4.5}, {4, 7.25, 9.7}},               // two pieces
        {{0, 6, 9}, {3, 1.0, 4.0}, {6, 4.9, 5.05 + 2}}, // out of order
        {{0, 3.987, 10}},                              // right before a keyframe, to the end
    };
    for (size_t i = 0; i < edits.size(); i++) {
      const std::string what = name + " edit " + std::to_string(i + 1);
      ExportJob job = jobFor(dir, path, edits[i], "auto");
      done = run(job);
      if (!done.outcome.ok || done.outcome.method == "gpu" || !done.outcome.fallbacks.empty()) {
        shardtest::reportFailure(__FILE__, __LINE__,
                                 what + ": " + done.outcome.method + " " + done.outcome.error + " " +
                                     (done.outcome.fallbacks.empty() ? "" : done.outcome.fallbacks.front()));
        continue;
      }
      CHECK_EQ(done.outcome.method, std::string(i == 0 && source.dropped.empty() ? "copy" : "smart"));
      const auto output = media::pathFromUtf8(done.outcome.path);
      checkPictures(output, edits[i], source, source.dropped.empty(), what);
      const std::vector<float> sound = fixture::decodeAudio(output);
      double length = 0;
      for (const media::Segment& segment : edits[i]) {
        length = std::max(length, segment.timelineStart + segment.sourceEnd - segment.sourceStart);
        const double beep = std::ceil(segment.sourceStart + 0.15);
        if (beep + 0.1 < segment.sourceEnd) {
          const double at = segment.timelineStart + beep - segment.sourceStart;
          CHECK(std::abs(onset(sound, at - 0.04) - at) < 0.006);
        }
      }
      media::MediaInfo info;
      std::string error;
      CHECK(media::probe(done.outcome.path, info, error));
      CHECK(std::abs(info.durationSec - length) < 0.04);
      std::printf("%-34s %-5s %.2f MB in %.2f s\n", what.c_str(), done.outcome.method.c_str(), done.outcome.sizeMb,
                  done.outcome.tookSec);

      // The GPU decodes across the joints as well.
      const std::vector<media::hw::Adapter> adapters = media::hw::adapters();
      media::VideoReaderOptions readerOptions;
      if (!adapters.empty())
        readerOptions.device = media::hw::createDevice(adapters.front(), error);
      media::VideoReader reader;
      if (readerOptions.device && reader.open(done.outcome.path, readerOptions, error) && reader.hardware()) {
        ff::FramePtr frame;
        int wrong = 0, count = 0;
        while (reader.next(frame, [] { return false; }) == media::VideoReader::Result::Frame) {
          wrong += fixture::frameNumber(*frame) != expectedAt(edits[i], reader.seconds(*frame), source);
          count++;
        }
        CHECK(reader.hardware());
        CHECK(count > 100);
        CHECK_EQ(wrong, 0);
      }
    }
  }

  // Not possible: another size, another codec, gaps, a limit below the size.
  const auto path = dir.path / "splice.mp4";
  ExportJob job = jobFor(dir, path, {{0, 1.5, 6}}, "smart");
  job.settings.resolution = "240p";
  CHECK(!run(job).outcome.ok);
  job = jobFor(dir, path, {{0, 1.5, 6}}, "smart");
  job.settings.encoder = "libx265";
  CHECK(!run(job).outcome.ok);
  job = jobFor(dir, path, {{0, 1.5, 6}, {6, 7, 8}}, "copy");
  CHECK(!run(job).outcome.ok);
  job = jobFor(dir, path, {{0, 1.5, 4}, {5, 4, 6}}, "smart");
  CHECK(!run(job).outcome.ok);
  job = jobFor(dir, path, {{0, 1.5, 6}}, "smart");
  job.settings.targetMb = 2;
  CHECK(!run(job).outcome.ok);
  // HEVC is copied when it was asked for and the cut allows it.
  fixture::Options hevc = options;
  hevc.encoder = "libx265";
  hevc.frames = 240;
  hevc.bframes = 0;
  const auto hevcPath = makeClip(dir, "hevc.mp4", hevc);
  job = jobFor(dir, hevcPath, {{0, 0, 4}}, "auto");
  job.settings.encoder = "libx265";
  Run done = run(job);
  CHECK(done.outcome.ok);
  CHECK_EQ(done.outcome.method, std::string("copy"));
  checkPictures(media::pathFromUtf8(done.outcome.path), {{0, 0, 4}}, hevc, true, "hevc copy");
}

void testSizes(const shardtest::TempDir& dir)
{
  fixture::Options options;
  options.width = 1280;
  options.height = 720;
  options.frames = 360;
  options.bitrateKbps = 20000;
  options.noise = true;
  options.audio = {{"Mix", 440, 0.2, 0}};
  const auto path = makeClip(dir, "noise.mp4", options);
  for (const std::string encoder : {"auto", "libx264"}) {
    for (const double target : {4.0, 1.0, 0.4}) {
      ExportJob job = jobFor(dir, path, {}, "auto");
      job.settings.targetMb = target;
      job.settings.encoder = encoder;
      const Run done = run(job);
      const double size = done.outcome.ok ? static_cast<double>(std::filesystem::file_size(
                                                media::pathFromUtf8(done.outcome.path))) /
                                                1048576
                                          : 0;
      std::printf("limit %.1f MB, %s: %.2f MB, %dx%d after %d attempts in %.2f s\n", target, encoder.c_str(), size,
                  done.outcome.width, done.outcome.height, done.outcome.attempts, done.outcome.tookSec);
      if (!done.outcome.ok)
        shardtest::reportFailure(__FILE__, __LINE__, done.outcome.error);
      CHECK(size > 0 && size <= target);
      CHECK(!done.outcome.overTarget);
      if (done.outcome.ok && target >= 1)
        checkPictures(media::pathFromUtf8(done.outcome.path), {{0, 0, 6}}, options, true, "limit");
    }
  }
  // 192 kbps of sound alone are more than this.
  const int files = filesIn(dir.path / "out");
  ExportJob job = jobFor(dir, path, {}, "auto");
  job.settings.targetMb = 0.1;
  Run done = run(job);
  CHECK(!done.outcome.ok);
  CHECK(done.outcome.error.find("Could not fit the export under 0.1 MB after 6 attempts (smallest was ") !=
        std::string::npos);
  bool retried = false;
  for (const ExportUpdate& update : done.updates)
    retried |= update.phase == "Encoding \xc2\xb7 retry 2";
  CHECK(retried);
  CHECK_EQ(filesIn(dir.path / "out"), files);
  job.settings.targetMb = 0;
  CHECK(!run(job).outcome.ok);
}

void testFailures(const shardtest::TempDir& dir)
{
  fixture::Options options;
  options.width = 1280;
  options.height = 720;
  options.frames = 900;
  options.audio = {{"Mix", 440, 0.2, 0}};
  const auto path = makeClip(dir, "long.mp4", options);
  const auto out = dir.path / "out";
  std::filesystem::remove_all(out);
  const std::vector<media::Segment> cut{{0, 0.5, 14}};

  // Cancelling, in every way an export can be running.
  for (const std::string method : {"software", "auto", "smart"}) {
    ExportJob job = jobFor(dir, path, cut, method);
    if (method == "auto")
      job.settings.resolution = "480p";
    const auto start = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point asked;
    const Run done = run(job, [&](const ExportUpdate& update) {
      if (update.percent < 2)
        return false;
      asked = std::chrono::steady_clock::now();
      return true;
    });
    CHECK(!done.outcome.ok);
    CHECK(done.outcome.cancelled);
    CHECK_EQ(done.outcome.error, std::string("Export cancelled"));
    CHECK_EQ(filesIn(out), 0);
    CHECK(asked > start && std::chrono::steady_clock::now() - asked < std::chrono::milliseconds(1500));
  }

  // Names never collide, and an existing file is never replaced.
  shardtest::writeFile(out / "long-edited.mp4", "mine");
  for (const char* expected : {"long-edited-2.mp4", "long-edited-3.mp4"}) {
    const Run done = run(jobFor(dir, path, {{0, 1, 3}}, "auto"));
    CHECK(done.outcome.ok);
    CHECK_EQ(utf8(media::pathFromUtf8(done.outcome.path).filename()), std::string(expected));
  }
  CHECK_EQ(std::filesystem::file_size(out / "long-edited.mp4"), uintmax_t(4));

  // An encoder this PC does not have: x264 does it, and says so.
  for (const std::string encoder : {"h264_amf", "h264_qsv", "av1_amf"}) {
    if (encoderWorks(encoder))
      continue;
    ExportJob job = jobFor(dir, path, {{0, 1, 2}}, "auto");
    job.settings.encoder = encoder;
    job.settings.resolution = "360p";
    const Run done = run(job);
    CHECK(done.outcome.ok);
    CHECK_EQ(done.outcome.encoder, std::string("libx264"));
    // A PC without any GPU decoder reports that as well.
    const auto& fallbacks = done.outcome.fallbacks;
    CHECK_EQ(std::count_if(fallbacks.begin(), fallbacks.end(), [&](const auto& f) { return f.starts_with(encoder + ":"); }), 1);
    CHECK(std::all_of(fallbacks.begin(), fallbacks.end(),
                      [&](const auto& f) { return f.starts_with(encoder + ":") || f.starts_with("hwdecode "); }));
  }

  // Errors a user can run into.
  ExportJob job = jobFor(dir, path, cut, "auto");
  job.input = utf8(dir.path / "missing.mp4");
  Run done = run(job);
  CHECK(!done.outcome.ok && done.outcome.error.starts_with("Export failed: "));
  job = jobFor(dir, path, {{0, 10, 99}}, "auto");
  CHECK(run(job).outcome.error.find("outside the source clip") != std::string::npos);
  job = jobFor(dir, path, cut, "auto");
  job.plan = {};
  CHECK(run(job).outcome.error.find("no clips to export") != std::string::npos);
  shardtest::writeFile(dir.path / "file", "x");
  job = jobFor(dir, path, cut, "auto");
  job.outputDir = utf8(dir.path / "file");
  CHECK(!run(job).outcome.ok);
  CHECK_EQ(filesIn(out), 3 + 3 - (encoderWorks("h264_amf") + encoderWorks("h264_qsv") + encoderWorks("av1_amf")));

  // Sound alone, starting before the picture: black, then the clip.
  job = jobFor(dir, path, {{1, 2, 3}}, "auto");
  job.plan.audio[0].segments = {{0.5, 0, 1}};
  done = run(job);
  CHECK(done.outcome.ok);
  checkPictures(media::pathFromUtf8(done.outcome.path), {{0.5, 2, 3}}, options, true, "lead-in");
  // No sound selected: no sound track.
  job = jobFor(dir, path, {{0, 2, 3}}, "software");
  job.plan.audio[0].included = false;
  done = run(job);
  media::MediaInfo info;
  std::string error;
  CHECK(media::probe(done.outcome.path, info, error));
  CHECK(info.audio.empty());
}

constexpr const char* kFakeWorker = "SHARD_TEST_FAKE_WORKER";

void setFakeWorker(const std::string& mode)
{
#ifdef _WIN32
  _putenv_s(kFakeWorker, mode.c_str());
#else
  setenv(kFakeWorker, mode.c_str(), 1);
#endif
}

// Stands in for a broken worker: begins a file, then crashes or ignores
// everything it is told.
int fakeWorker(const std::string& mode)
{
  std::string line;
  std::getline(std::cin, line);
  const ExportJob job = jobFromJson(line);
  shardtest::writeFile(media::pathFromUtf8(job.outputDir) / temporaryName(job.id), "unfinished");
  std::printf("%s\n", toJson(ExportUpdate{}).c_str());
  std::fflush(stdout);
  if (mode == "hang")
    std::this_thread::sleep_for(std::chrono::seconds(60));
  std::_Exit(3);
}

// The worker as the app runs it.
void testClient(const shardtest::TempDir& dir, const std::string& worker, const std::string& program)
{
  fixture::Options options;
  options.width = 1280;
  options.height = 720;
  options.frames = 1800;
  options.audio = {{"Mix", 440, 0.2, 0}};
  const auto path = makeClip(dir, "client.mp4", options);
  const auto out = dir.path / "out";
  std::filesystem::remove_all(out);

  std::mutex mutex;
  std::condition_variable wake;
  std::vector<ExportOutcome> outcomes;
  std::atomic<int> updates{0};
  ExportClient::Events events;
  events.update = [&](const ExportUpdate&) { updates++; };
  events.done = [&](const ExportOutcome& outcome) {
    std::lock_guard lock(mutex);
    outcomes.push_back(outcome);
    wake.notify_all();
  };
  events.log = [](const std::string& line) { std::fprintf(stderr, "worker: %s\n", line.c_str()); };
  const auto outcome = [&](int seconds) {
    std::unique_lock lock(mutex);
    wake.wait_for(lock, std::chrono::seconds(seconds), [&] { return !outcomes.empty(); });
    CHECK_EQ(outcomes.size(), size_t(1));
    const ExportOutcome result = outcomes.empty() ? ExportOutcome{} : outcomes.front();
    outcomes.clear();
    return result;
  };
  std::string error;
  {
    ExportClient client(worker, events);
    ExportJob job = jobFor(dir, path, {{0, 1, 6}}, "auto");
    job.settings.resolution = "480p";
    CHECK(client.start(job, error));
    CHECK(client.busy());
    CHECK(!client.start(job, error)); // one at a time
    ExportOutcome result = outcome(60);
    CHECK(result.ok);
    if (!result.ok)
      std::fprintf(stderr, "%s\n", result.error.c_str());
    CHECK(updates > 1);
    CHECK(std::filesystem::exists(media::pathFromUtf8(result.path)));
    CHECK_EQ(filesIn(out), 1);

    // Cancel halfway.
    updates = 0;
    job = jobFor(dir, path, {}, "software");
    CHECK(client.start(job, error));
    for (int i = 0; i < 2000 && updates < 4; i++)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    client.cancel();
    result = outcome(10);
    CHECK(!result.ok && result.cancelled);
    CHECK_EQ(filesIn(out), 1);
    CHECK(!client.busy());

    // A bad job is answered, not crashed on.
    job.id = "no spaces allowed";
    CHECK(client.start(job, error));
    result = outcome(10);
    CHECK(!result.ok && !result.cancelled && !result.error.empty());

    // Closing the app in the middle of an export.
    updates = 0;
    job.id = "leaving";
    CHECK(client.start(job, error));
    for (int i = 0; i < 2000 && updates < 4; i++)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(outcome(1).cancelled);
  CHECK_EQ(filesIn(out), 1);

  std::vector<ExportEncoderInfo> encoders;
  CHECK(ExportClient::listEncoders(worker, encoders, error));
  CHECK(encoders.size() >= 3);
  CHECK(encoders == detectEncoders());
  int preferred = 0;
  for (const ExportEncoderInfo& encoder : encoders)
    preferred += encoder.preferred;
  CHECK_EQ(preferred, 1);

  // Workers that crash and workers that hang leave nothing behind either.
  const std::string self = utf8(std::filesystem::canonical(media::pathFromUtf8(program)));
  for (const std::string mode : {"crash", "hang"}) {
    setFakeWorker(mode);
    ExportClient client(self, events);
    updates = 0;
    ExportJob job = jobFor(dir, path, {}, "auto");
    CHECK(client.start(job, error));
    for (int i = 0; i < 1000 && updates < 1; i++)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK_EQ(updates.load(), 1);
    if (mode == "hang") {
      CHECK_EQ(filesIn(out), 2);
      client.cancel();
    }
    const ExportOutcome result = outcome(10);
    CHECK(!result.ok);
    CHECK_EQ(result.cancelled, mode == "hang");
    if (mode == "crash")
      CHECK(result.error.find("code 3") != std::string::npos);
    CHECK_EQ(filesIn(out), 1);
  }

  ExportClient missing(utf8(dir.path / "nothing.exe"), events);
  CHECK(!missing.start(jobFor(dir, path, {}, "auto"), error));
  CHECK(!error.empty());
  CHECK(!missing.busy());
}

} // namespace

int main(int argc, char** argv)
{
  if (const char* mode = std::getenv(kFakeWorker))
    return fakeWorker(mode);
  media::setLogSink([](const std::string& line) { std::fprintf(stderr, "%s\n", line.c_str()); });
  shardtest::TempDir dir;
  const std::string only = argc > 2 ? argv[2] : "";
  const auto wanted = [&](const char* name) { return only.empty() || only == name; };
  if (wanted("parts"))
    testParts();
  if (wanted("rendering"))
    testRendering(dir);
  if (wanted("splicing"))
    testSplicing(dir);
  if (wanted("sizes"))
    testSizes(dir);
  if (wanted("failures"))
    testFailures(dir);
  if (wanted("client") && argc > 1)
    testClient(dir, argv[1], argv[0]);
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

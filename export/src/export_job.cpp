#include "export_job.h"

#include "audio_track.h"
#include "encoders.h"
#include "hw_device.h"
#include "mp4_output.h"
#include "pixels.h"
#include "platform.h"
#include "render.h"
#include "shard/media/timeline.h"
#include "splice.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <system_error>

namespace shard::exporter {

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kMaxAttempts = 6;
// Container overhead and rate control that overshoots a little.
constexpr double kTargetMargin = 0.90;
// A copy has a known size, apart from the few pictures around the cuts.
constexpr double kCopyMargin = 0.97;
constexpr double kMaxDurationErrorSec = 0.35;
constexpr auto kUpdateInterval = std::chrono::milliseconds(100);

struct Cancelled {};

double secondsSince(Clock::time_point start) { return std::chrono::duration<double>(Clock::now() - start).count(); }

std::string megabytes(double value)
{
  char text[32];
  snprintf(text, sizeof text, "%g", value);
  return text;
}

std::string upperFirst(std::string text)
{
  if (!text.empty() && text[0] >= 'a' && text[0] <= 'z')
    text[0] = static_cast<char>(text[0] - 'a' + 'A');
  return text;
}

class Job {
public:
  Job(const ExportJob& job, const JobEvents& events, ExportOutcome& outcome)
      : job_(job), events_(events), outcome_(outcome)
  {
  }
  ~Job()
  {
    // Nothing is left behind unless it was renamed.
    std::error_code ignored;
    if (!temporary_.empty())
      std::filesystem::remove(temporary_, ignored);
  }

  void run()
  {
    prepare();
    if (tryCopy())
      return;
    encode();
  }

private:
  // ---- setup

  void prepare()
  {
    std::string error;
    if (!media::probe(job_.input, info_, error))
      throw std::runtime_error(error);
    const double targetMb = job_.settings.targetMb;
    if (!std::isfinite(targetMb) || targetMb <= 0)
      throw std::runtime_error("Export target size must be greater than zero");
    targetBytes_ = static_cast<int64_t>(std::floor(targetMb * 1024 * 1024));
    const media::TimelinePlan plan = media::validatePlan(job_.plan, info_);
    const media::TimelineRange range = media::occupiedRange(plan);
    duration_ = range.duration();
    if (!(duration_ > 0))
      throw std::runtime_error("The edited timeline has no clips to export");
    pieces_ = media::timelinePieces(plan.video, range.start, range.end);
    for (media::TimelinePiece& piece : pieces_) {
      piece.timelineStart -= range.start;
      piece.timelineEnd -= range.start;
    }
    source_ = info_.video ? Size{info_.video->width, info_.video->height} : Size{1920, 1080};
    size_ = pickResolution(job_.settings.resolution, source_);
    readSourceFacts();
    frames_ = std::max<int64_t>(1, std::llround(duration_ * av_q2d(frameRate_)));

    const std::filesystem::path directory = media::pathFromUtf8(job_.outputDir);
    std::error_code failed;
    std::filesystem::create_directories(directory, failed);
    if (failed)
      throw std::runtime_error("The export folder could not be created: " + failed.message());
    temporary_ = directory / temporaryName(job_.id);
    const std::u8string text = temporary_.u8string();
    temporaryUtf8_.assign(text.begin(), text.end());

    update("Preparing export", 0);
    if (!plan.audio.empty()) {
      audio_ = std::make_unique<AudioTrack>();
      if (!audio_->open(job_.input, plan.audio, range.start, duration_, error))
        throw std::runtime_error(error);
    }
  }

  void readSourceFacts()
  {
    std::string error;
    const ff::InputPtr input = ff::openInput(job_.input, error);
    if (!input)
      throw std::runtime_error(error);
    av_dict_copy(&metadata_.dictionary, input->metadata, 0);
    const int index = ff::videoStreamIndex(input.get());
    frameRate_ = {30, 1};
    if (index >= 0) {
      const AVStream* stream = input->streams[index];
      frameRate_ = ff::frameRate(input.get(), stream);
      tenBit_ = info_.video->tenBit;
      hardwareCodec_ = stream->codecpar->codec_id == AV_CODEC_ID_H264 ||
                       stream->codecpar->codec_id == AV_CODEC_ID_HEVC || stream->codecpar->codec_id == AV_CODEC_ID_AV1;
    }
  }

  // ---- progress

  void update(const std::string& phase, double doneSec)
  {
    const double fraction = duration_ > 0 ? std::clamp(doneSec / duration_, 0.0, 1.0) : 0;
    ExportUpdate next;
    next.phase = phase;
    // Packets arrive in decoding order, so times step back now and then.
    best_ = phase == phase_ && attempt_ == shownAttempt_ ? std::max(best_, fraction) : fraction;
    phase_ = phase;
    shownAttempt_ = attempt_;
    next.percent = best_ * 100;
    next.elapsedSec = best_ * duration_;
    next.totalSec = duration_;
    next.attempt = std::max(1, attempt_);
    const double took = secondsSince(attemptStart_);
    if (best_ > 0.01 && took > 0.3)
      next.etaSec = took / best_ * (1 - best_);
    events_.update(next);
    lastUpdate_ = Clock::now();
  }

  void throttledUpdate(const std::string& phase, double doneSec)
  {
    if (phase != phase_ || Clock::now() - lastUpdate_ >= kUpdateInterval)
      update(phase, doneSec);
  }

  void checkCancelled() const
  {
    if (events_.cancelled())
      throw Cancelled();
  }

  void fellBack(const std::string& way, const std::string& reason)
  {
    const std::string line = way + ": " + reason;
    ff::log("[shard-export] " + line);
    outcome_.fallbacks.push_back(line);
  }

  // ---- without re-encoding

  // True when the export is finished.
  bool tryCopy()
  {
    const std::string& method = job_.method;
    const bool forced = method == "copy" || method == "smart";
    if (method != "auto" && !forced)
      return false;
    const auto giveUp = [&](const std::string& reason, bool report) {
      if (forced)
        throw std::runtime_error("Cannot export by copying: " + reason);
      if (report)
        fellBack("copy", reason);
      return false;
    };
    if (!info_.video || size_ != source_)
      return giveUp("the size changes", false);
    const ExportEncoderInfo* encoder = findEncoder(job_.settings.encoder);
    // "auto" promises H.264, which plays everywhere; another codec is only
    // kept when it was asked for.
    const std::string codec = encoder ? encoder->codec : "h264";
    if (info_.video->codec != codec || (tenBit_ && codec == "h264"))
      return giveUp("the video is not " + codec, false);

    SpliceJob splice;
    splice.input = job_.input;
    splice.pieces = pieces_;
    splice.allowEncoding = method != "copy";
    Splicer splicer;
    std::string error;
    if (!splicer.plan(splice, error))
      return giveUp(error, false);
    const double audioBytes = audio_ ? duration_ * kAudioKbps * 1000 / 8 : 0;
    if (static_cast<double>(splicer.estimatedBytes()) + audioBytes >
        static_cast<double>(targetBytes_) * kCopyMargin)
      return giveUp("the result would be larger than " + megabytes(job_.settings.targetMb) + " MB", false);

    attempt_ = 1;
    attemptStart_ = Clock::now();
    update("Encoding", 0);
    bool stopped = false;
    const auto progress = [&](double seconds) {
      throttledUpdate("Encoding", seconds);
      stopped = events_.cancelled();
      return !stopped;
    };
    if (!splicer.write(temporaryUtf8_, audio_.get(), progress, error)) {
      if (stopped)
        throw Cancelled();
      return giveUp(error, true);
    }
    checkCancelled();
    if (!checkFile(error) || !splicer.verify(temporaryUtf8_, error))
      return giveUp(error, true);
    if (fileSize() > targetBytes_)
      return giveUp("the result is too large", true);
    outcome_.method = splicer.copiesOnly() ? "copy" : "smart";
    outcome_.encoder = splicer.copiesOnly() ? "" : "libx264";
    publish();
    return true;
  }

  // ---- re-encoding

  std::vector<RenderPath> pathsFor(const std::string& encoder) const
  {
    if (job_.method == "gpu")
      return {RenderPath::Gpu};
    if (job_.method == "hwdecode")
      return {RenderPath::HardwareDecode};
    if (job_.method == "software")
      return {RenderPath::Software};
    std::vector<RenderPath> paths;
    if (hardwareCodec_) {
      const ExportEncoderInfo* facts = findEncoder(encoder);
      if (facts && facts->hardware && !tenBit_)
        paths.push_back(RenderPath::Gpu);
      paths.push_back(RenderPath::HardwareDecode);
    }
    paths.push_back(RenderPath::Software);
    return paths;
  }

  // Decoding on the encoder's own GPU lets pictures stay there. CPU encoders
  // use the main display's.
  const ff::BufferRef& deviceFor(const std::string& encoder)
  {
    const ExportEncoderInfo* facts = findEncoder(encoder);
    const std::string vendor = facts && facts->hardware ? facts->vendor : "";
    const auto [entry, added] = devices_.try_emplace(vendor);
    if (added) {
      std::string error;
      for (const media::hw::Adapter& adapter : media::hw::adapters()) {
        if (!vendor.empty() && adapter.vendor != vendor)
          continue;
        entry->second = media::hw::createDevice(adapter, error);
        if (entry->second)
          break;
      }
    }
    return entry->second;
  }

  void encode()
  {
    std::vector<std::string> encoders;
    if (job_.settings.encoder == "auto") {
      encoders = automaticEncoders();
    } else {
      const ExportEncoderInfo* encoder = findEncoder(job_.settings.encoder);
      const bool usable = encoder && (!encoder->hardware || encoderWorks(encoder->id));
      if (!usable)
        fellBack(job_.settings.encoder, "not available on this PC");
      encoders = {usable ? encoder->id : "libx264"};
    }
    if (job_.method == "software" && job_.settings.encoder == "auto")
      encoders = {"libx264"};

    const int audioKbps = audio_ ? kAudioKbps : 0;
    int bitrate = std::max(
        100, static_cast<int>(std::lround(static_cast<double>(targetBytes_) * 8 * kTargetMargin / duration_ / 1000 -
                                          audioKbps)));
    size_t encoder = 0;
    std::vector<RenderPath> paths = pathsFor(encoders[0]);
    size_t path = 0;
    double previousBytes = -1;
    double actualBytes = 0;
    std::string note;
    for (attempt_ = 1; attempt_ <= kMaxAttempts;) {
      checkCancelled();
      RenderJob render;
      render.input = job_.input;
      render.pieces = pieces_;
      render.frameRate = frameRate_;
      render.frames = frames_;
      render.size = size_;
      render.encoder = encoders[encoder];
      render.bitrateKbps = bitrate;
      render.quality = attempt_ == 1;
      render.path = paths[path];
      if (render.path != RenderPath::Software)
        render.device = deviceFor(render.encoder);
      std::string error;
      attemptStart_ = Clock::now();
      const RenderResult result = renderOnce(render, actualBytes, error);
      checkCancelled();
      if (result != RenderResult::Done) {
        const std::string way = std::string(pathName(render.path)) + " " + render.encoder;
        const bool brokenEncoder = result == RenderResult::EncoderFailed && render.path != RenderPath::Gpu;
        if (!brokenEncoder && path + 1 < paths.size()) {
          fellBack(way, error);
          path++;
          if (paths[path] == RenderPath::Software)
            update("Retrying with software decoding", 0);
          continue;
        }
        if (encoder + 1 < encoders.size()) {
          fellBack(way, error);
          encoder++;
          if (encoders[encoder] == "libx264")
            update("Falling back to x264", 0);
          // Whatever worked for decoding is kept.
          paths = pathsFor(encoders[encoder]);
          path = 0;
          continue;
        }
        throw std::runtime_error(error);
      }
      outcome_.method = pathName(render.path);
      outcome_.encoder = render.encoder;
      outcome_.width = size_.width;
      outcome_.height = size_.height;
      if (actualBytes <= static_cast<double>(targetBytes_)) {
        publish();
        return;
      }

      const double ratio = static_cast<double>(targetBytes_) / actualBytes;
      // The quality attempt did not aim at the bitrate. Start fitting at the
      // full budget; only scale a bitrate that an attempt actually used.
      const int next =
          attempt_ == 1 ? bitrate : std::max(100, static_cast<int>(std::floor(bitrate * ratio * 0.96)));
      const bool stalled = previousBytes >= 0 && actualBytes >= previousBytes * 0.95;
      previousBytes = actualBytes;
      if (attempt_ > 1 && (stalled || next >= bitrate - 1) && (size_.width > 640 || size_.height > 360)) {
        size_ = pickResolution(size_.height >= 1080 ? "720p" : size_.height >= 720 ? "480p" : "360p", size_);
        bitrate = std::max(100, std::min(next, static_cast<int>(std::floor(bitrate * 0.80))));
        note = "Reducing resolution";
      } else {
        bitrate = next;
        note = "Correcting file size";
      }
      attempt_++;
      if (attempt_ <= kMaxAttempts)
        update(note, 0);
    }
    attempt_ = kMaxAttempts;
    char smallest[32];
    snprintf(smallest, sizeof smallest, "%.2f", actualBytes / (1024 * 1024));
    throw std::runtime_error("Could not fit the export under " + megabytes(job_.settings.targetMb) + " MB after " +
                             std::to_string(kMaxAttempts) + " attempts (smallest was " + smallest + " MB)");
  }

  // One complete file. Sets its size, or an estimate when it was given up
  // early because it already is too large.
  RenderResult renderOnce(const RenderJob& render, double& bytes, std::string& error)
  {
    const std::string phase = attempt_ == 1 ? "Encoding" : "Encoding \xc2\xb7 retry " + std::to_string(attempt_);
    Mp4Output output;
    bool tooLarge = false;
    const double rate = av_q2d(render.frameRate);
    RenderEvents events;
    events.cancelled = events_.cancelled;
    events.opened = [&](const AVCodecContext& context, std::string& problem) {
      AVCodecParameters* raw = avcodec_parameters_alloc();
      const std::unique_ptr<AVCodecParameters, void (*)(AVCodecParameters*)> parameters(
          raw, [](AVCodecParameters* p) { avcodec_parameters_free(&p); });
      if (!raw || avcodec_parameters_from_context(raw, &context) < 0) {
        problem = "Out of memory";
        return false;
      }
      update(phase, 0);
      return output.open(temporaryUtf8_, *raw, context.time_base, render.frameRate, audio_.get(),
                         metadata_.dictionary, problem);
    };
    events.packet = [&](AVPacket& packet, std::string& problem) {
      const double time = static_cast<double>(packet.pts) / rate;
      if (!output.writeVideo(packet, problem))
        return false;
      throttledUpdate(phase, time);
      tooLarge = output.bytes() > targetBytes_;
      if (tooLarge)
        bytes = static_cast<double>(output.bytes()) /
                std::clamp(static_cast<double>(output.videoPackets()) / static_cast<double>(render.frames), 0.01, 1.0);
      return !tooLarge;
    };
    const RenderResult result = renderVideo(render, events, error);
    if (tooLarge && result == RenderResult::Stopped)
      return RenderResult::Done; // the caller tries again smaller
    if (result != RenderResult::Done)
      return result;
    if (!output.finish(error))
      throw std::runtime_error(error);
    if (output.videoPackets() != render.frames) {
      error = "the encoder returned " + std::to_string(output.videoPackets()) + " of " +
              std::to_string(render.frames) + " pictures";
      return RenderResult::Failed;
    }
    bytes = static_cast<double>(fileSize());
    if (bytes > static_cast<double>(targetBytes_))
      return RenderResult::Done;
    if (!checkFile(error) || (render.path == RenderPath::Gpu && !checkPicture(error)))
      return RenderResult::Failed;
    return RenderResult::Done;
  }

  // ---- the result

  int64_t fileSize() const
  {
    std::error_code failed;
    const auto size = std::filesystem::file_size(temporary_, failed);
    if (failed || size == 0)
      throw std::runtime_error("The export produced an empty output file");
    return static_cast<int64_t>(size);
  }

  bool checkFile(std::string& error) const
  {
    media::MediaInfo result;
    if (!media::probe(temporaryUtf8_, result, error))
      return false;
    const double off = std::abs(result.durationSec - duration_);
    if (off <= std::max(kMaxDurationErrorSec, 2 / av_q2d(frameRate_)) && result.video &&
        result.audio.size() == (audio_ ? 1u : 0u))
      return true;
    char text[96];
    snprintf(text, sizeof text, "Export verification failed: expected %.3fs, received %.3fs", duration_,
             result.durationSec);
    error = text;
    return false;
  }

  // Pictures that never left the GPU were never looked at. One look at the
  // middle of the longest piece finds drivers that deliver green frames.
  bool checkPicture(std::string& error) const
  {
    const media::TimelinePiece* longest = nullptr;
    for (const media::TimelinePiece& piece : pieces_) {
      if (!piece.gap && (!longest || piece.timelineEnd - piece.timelineStart >
                                         longest->timelineEnd - longest->timelineStart))
        longest = &piece;
    }
    if (!longest)
      return true;
    const double middle = (longest->timelineEnd - longest->timelineStart) / 2;
    return picturesMatch(job_.input, longest->sourceStart + middle, temporaryUtf8_, longest->timelineStart + middle,
                         error);
  }

  void publish()
  {
    checkCancelled();
    const double bytes = static_cast<double>(fileSize());
    const std::filesystem::path directory = temporary_.parent_path();
    std::filesystem::path name = media::pathFromUtf8(job_.input).stem();
    name += "-edited";
    for (int suffix = 1; suffix < 10000; suffix++) {
      std::filesystem::path target = directory / name;
      if (suffix > 1)
        target += "-" + std::to_string(suffix);
      target += ".mp4";
      if (renameNew(temporary_, target)) {
        const std::u8string text = target.u8string();
        outcome_.path.assign(text.begin(), text.end());
        temporary_.clear();
        break;
      }
      std::error_code ignored;
      if (!std::filesystem::exists(target, ignored))
        throw std::runtime_error("The finished export could not be moved to " + directory.string());
    }
    if (outcome_.path.empty())
      throw std::runtime_error("Could not allocate a unique export filename");
    outcome_.ok = true;
    outcome_.sizeMb = std::round(bytes / (1024 * 1024) * 100) / 100;
    outcome_.width = size_.width;
    outcome_.height = size_.height;
    outcome_.attempts = attempt_;
    update(phase_, duration_);
  }

  struct Metadata {
    AVDictionary* dictionary = nullptr;
    ~Metadata() { av_dict_free(&dictionary); }
  };

  const ExportJob& job_;
  const JobEvents& events_;
  ExportOutcome& outcome_;

  media::MediaInfo info_;
  std::vector<media::TimelinePiece> pieces_;
  double duration_ = 0;
  int64_t frames_ = 0;
  int64_t targetBytes_ = 0;
  AVRational frameRate_{30, 1};
  Size source_;
  Size size_;
  bool tenBit_ = false;
  bool hardwareCodec_ = false;
  Metadata metadata_;
  std::map<std::string, ff::BufferRef> devices_;
  std::unique_ptr<AudioTrack> audio_;
  std::filesystem::path temporary_;
  std::string temporaryUtf8_;

  int attempt_ = 0;
  Clock::time_point attemptStart_ = Clock::now();
  std::string phase_;
  int shownAttempt_ = 0;
  double best_ = 0;
  Clock::time_point lastUpdate_;
};

} // namespace

ExportOutcome runExport(const ExportJob& job, const JobEvents& events)
{
  ExportOutcome outcome;
  const Clock::time_point start = Clock::now();
  try {
    Job(job, events, outcome).run();
  } catch (const Cancelled&) {
    outcome.cancelled = true;
    outcome.error = "Export cancelled";
  } catch (const std::exception& exception) {
    outcome.cancelled = events.cancelled();
    outcome.error = outcome.cancelled ? "Export cancelled" : "Export failed: " + upperFirst(exception.what());
  }
  outcome.tookSec = secondsSince(start);
  return outcome;
}

} // namespace shard::exporter

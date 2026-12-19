// Threads:
//   mix      pulls every stream's feed, mixes one block per 21.3 ms on the
//            media clock and calls the sinks.
//   control  turns the configuration into streams: opens, closes and replaces
//            them and runs the isolation controller. All slow device work
//            happens here or on the streams' own threads.
// The control thread publishes an immutable MixGraph; the mix thread picks up
// the newest one before each block. A stream is destroyed on the control
// thread, once no graph refers to it any more.
#include "audio/engine_impl.h"

#include "audio/isolation_controller.h"
#include "audio/mixer.h"
#include "log.h"
#include "media/clock.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace shard::audio {

namespace {

constexpr int64_t kIsolationPassUs = 1'000'000;
constexpr int64_t kBusyPassUs = 20'000;
// A replacement stream takes over once it has run for longer than the mix
// latency, or when it did not start within the limit.
constexpr int64_t kHandoverSettleUs = 80'000;
constexpr int64_t kHandoverLimitUs = 1'000'000;

struct WantedStream {
  size_t row = 0;
  std::string rowKey; // same row across configurations, also when it moved
  StreamSpec spec;
  std::string name;
  uint32_t mixes = 0;
  float gain = 1;
};

struct LiveStream {
  std::shared_ptr<SourceNode> node;
  size_t row = 0;
  std::string rowKey;
  uint32_t mixes = 0;
  float gain = 1;
  // While a row changes how it is captured (whole device <-> per process), the
  // old streams keep playing (retiring) until the new ones deliver (waiting).
  bool waiting = false;
  bool retiring = false;
  int64_t handoverDeadlineUs = 0;
  bool arrivalTimingReported = false;
  float reportedDelayMs = 0;
};

std::string deviceIdOf(const AudioSourceConfig& source)
{
  std::string lowered = source.id;
  std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return lowered.empty() || lowered == "default" ? "default" : source.id;
}

bool sameSources(const std::vector<AudioSourceConfig>& a, const std::vector<AudioSourceConfig>& b)
{
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const AudioSourceConfig& x, const AudioSourceConfig& y) {
    return x.id == y.id && x.name == y.name && x.kind == y.kind && x.window == y.window && x.gain == y.gain &&
           x.enabled == y.enabled && x.excludeFromDesktop == y.excludeFromDesktop;
  });
}

int mixCountOf(const std::vector<AudioSourceConfig>& sources)
{
  return std::min(static_cast<int>(audioTrackTitles(sources).size()), kMaxMixes);
}

class Engine final : public DiagnosticEngine {
public:
  explicit Engine(std::unique_ptr<CaptureBackend> backend)
    : backend_(std::move(backend)), isolation_(*backend_, [this] { wakeControl(); })
  {
  }

  ~Engine() override
  {
    // The mix thread leaves first, so the control thread holds the last
    // reference to every stream when it closes them.
    stopThread(mix_, quitMix_, mixWake_);
    stopThread(control_, quitControl_, controlWake_);
  }

  void setSources(const std::vector<AudioSourceConfig>& sources) override
  {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (sameSources(sources, sources_))
        return;
      sources_ = sources;
      dirty_ = true;
      mixCount_ = mixCountOf(sources);
    }
    controlWake_.notify_all();
  }

  int addSink(BlockSink sink) override
  {
    std::lock_guard<std::recursive_mutex> sinkLock(sinkMutex_);
    const int id = nextSink_++;
    sinks_.push_back({id, std::move(sink)});
    if (sinkCount_++ == 0) {
      std::shared_ptr<const MixGraph> old;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = true;
        run_++;
        dirty_ = true;
        // Sources may have moved to other mixes since the last run. Its graph
        // must not sound in this one, whose listeners name the mixes anew.
        // Every node in it still belongs to the control thread.
        std::swap(published_, old);
      }
      if (!mix_.joinable()) {
        control_ = std::thread([this] { controlLoop(); });
        mix_ = std::thread([this] { mixLoop(); });
      }
      mixWake_.notify_all();
      controlWake_.notify_all();
    }
    return id;
  }

  void removeSink(int id) override
  {
    // The mix thread holds this mutex while it calls sinks, so nothing calls
    // the sink once the lock is ours. A sink may remove itself.
    std::lock_guard<std::recursive_mutex> sinkLock(sinkMutex_);
    const auto it = std::find_if(sinks_.begin(), sinks_.end(), [&](const Sink& sink) { return sink.id == id; });
    if (it == sinks_.end() || it->removed)
      return;
    it->removed = true;
    if (!dispatching_)
      sinks_.erase(it);
    if (--sinkCount_ == 0) {
      {
        std::lock_guard<std::mutex> lock(mutex_);
        running_ = false;
      }
      controlWake_.notify_all();
    }
  }

  int mixCount() const override { return mixCount_; }

  std::vector<StreamDiagnostics> streams() const override
  {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<StreamDiagnostics> out;
    if (!published_)
      return out;
    for (const MixInput& input : published_->inputs) {
      const SourceNode& node = *input.node;
      StreamDiagnostics entry;
      entry.name = node.name;
      entry.state = node.stream ? node.stream->state() : StreamState::Failed;
      entry.mixes = input.mixes;
      entry.correctionPpm = node.correctionPpm;
      entry.offsetMs = node.offsetMs;
      entry.delayMs = node.delayMs;
      entry.arrivalTimed = node.arrivalTimed;
      entry.gaps = node.gaps;
      entry.resyncs = node.resyncs;
      entry.lateFrames = node.lateFrames;
      out.push_back(std::move(entry));
    }
    return out;
  }

private:
  struct Sink {
    int id = 0;
    BlockSink call;
    bool removed = false; // erased once no call is in progress
  };

  void stopThread(std::thread& thread, bool& quit, std::condition_variable& wake)
  {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      quit = true;
    }
    wake.notify_all();
    if (thread.joinable())
      thread.join();
  }

  void wakeControl()
  {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      sessionsChanged_ = true;
    }
    controlWake_.notify_all();
  }

  // ------------------------------------------------------------ mix thread --

  void mixLoop()
  {
    const ThreadRole role(ThreadRole::Role::Mix, "shard: audio mix");
    DeadlineTimer timer;
    Mixer mixer;
    uint64_t run = 0;
    uint64_t graph = 0;
    for (;;) {
      {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!running_ && !quitMix_) {
          mixer.clear();
          graph = 0;
          controlWake_.notify_all(); // the streams are no longer in use
          mixWake_.wait(lock, [&] { return running_ || quitMix_; });
        }
        if (quitMix_)
          return;
        if (run != run_) {
          run = run_;
          mixer.clear();
          graph = 0;
          mixer.start(mediaNowUs());
        }
      }
      timer.waitUntilUs(mixer.nextDueUs());
      if (const int64_t skipped = mixer.skipAfterPause(mediaNowUs()))
        logFormat("[audio][warn] event=mix_resumed skipped_blocks=%lld reason=clock_jump",
                  static_cast<long long>(skipped));
      bool switched = false;
      {
        std::lock_guard<std::mutex> lock(mutex_);
        if (published_ && graph != publishedId_) {
          graph = publishedId_;
          mixer.setGraph(published_);
          switched = true;
        }
      }
      const MixBlock& block = mixer.render();
      if (switched)
        controlWake_.notify_all(); // streams of the old graph can be closed
      dispatch(block, run);
    }
  }

  void dispatch(const MixBlock& block, uint64_t run)
  {
    std::lock_guard<std::recursive_mutex> sinkLock(sinkMutex_);
    {
      // A new run may have begun while this block was waited for. Its listeners
      // must not get the last block of the old one, with the old mixes.
      std::lock_guard<std::mutex> lock(mutex_);
      if (run != run_)
        return;
    }
    dispatching_ = true;
    for (size_t i = 0; i < sinks_.size(); i++) {
      if (!sinks_[i].removed)
        sinks_[i].call(block);
    }
    dispatching_ = false;
    std::erase_if(sinks_, [](const Sink& sink) { return sink.removed; });
  }

  // -------------------------------------------------------- control thread --

  void controlLoop()
  {
    const ThreadRole role(ThreadRole::Role::Control, "shard: audio control");
    int64_t nextPassUs = 0;
    for (;;) {
      bool running = false;
      bool dirty = false;
      bool sessionsChanged = false;
      std::vector<AudioSourceConfig> sources;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        const auto due = [&] { return quitControl_ || dirty_ || sessionsChanged_ || running_ != capturing_; };
        if (!due()) {
          if (!retired_.empty() || handoverPending())
            controlWake_.wait_for(lock, std::chrono::microseconds(kBusyPassUs));
          else if (capturing_)
            controlWake_.wait_for(lock, std::chrono::microseconds(std::max<int64_t>(nextPassUs - mediaNowUs(), 0)), due);
          else
            controlWake_.wait(lock, due);
        }
        if (quitControl_)
          break;
        running = running_;
        sessionsChanged = std::exchange(sessionsChanged_, false);
        if (running && dirty_) {
          dirty = std::exchange(dirty_, false);
          sources = sources_;
        } else if (!running) {
          dirty_ = false; // addSink() marks it again
        }
      }
      capturing_ = running;
      if (!running) {
        stopCapture();
      } else {
        if (dirty)
          plan(sources);
        const int64_t now = mediaNowUs();
        if (dirty || sessionsChanged || now >= nextPassUs) {
          nextPassUs = now + kIsolationPassUs;
          isolated_ = isolation_.reconcile([this](size_t row, const StreamSpec& spec) { return streamOf(row, spec); });
          syncStreams();
          reportStreams();
        }
        finishHandovers();
        publish();
      }
      closeRetired();
    }
    stopCapture();
    retired_.clear();
  }

  bool handoverPending() const
  {
    return std::any_of(live_.begin(), live_.end(), [](const LiveStream& s) { return s.waiting || s.retiring; });
  }

  // Turns the configuration into the streams that do not depend on running
  // processes, and the rows the isolation controller takes over.
  void plan(const std::vector<AudioSourceConfig>& sources)
  {
    const AudioRoutePlan routes = routeAudioSources(sources, backend_->processLoopbackSupported());
    if (routes.isolationUnavailable)
      logLine("[audio-isolation][warn] event=isolation_state state=unavailable "
              "reason=process_loopback_unsupported fallback=duplicate_capture "
              "effect=\"isolated apps are also recorded in Desktop audio\"");
    direct_.clear();
    rowKeys_.assign(sources.size(), {});
    gains_.clear();
    std::vector<IsolationRow> isolationRows;
    for (size_t row = 0; row < sources.size(); row++) {
      const AudioSourceConfig& source = sources[row];
      const std::string exe = source.kind == "process" ? isolationExeFromWindow(source.window) : std::string();
      const std::string device = deviceIdOf(source);
      std::string key = source.kind + "|" + (source.kind == "process" ? exe : device);
      const auto repeats = std::count_if(rowKeys_.begin(), rowKeys_.begin() + static_cast<std::ptrdiff_t>(row),
                                         [&](const std::string& other) { return other.starts_with(key + "#"); });
      rowKeys_[row] = key + "#" + std::to_string(repeats);
      gains_.push_back(source.gain);

      switch (routes.routes[row]) {
      case AudioRowRoute::Disabled:
        break;
      case AudioRowRoute::IsolatedApp:
        isolationRows.push_back({IsolationRow::Kind::App, row, source.name, exe, {}});
        break;
      case AudioRowRoute::FilteredDesktop:
        isolationRows.push_back({IsolationRow::Kind::Desktop, row, source.name, {}, device});
        break;
      case AudioRowRoute::AppWindow:
        addDirect(row, {StreamSpec::Kind::AppWindow, exe, {}}, source);
        break;
      case AudioRowRoute::Device:
        addDirect(row, {source.kind == "input" ? StreamSpec::Kind::Input : StreamSpec::Kind::Output, device, {}}, source);
        break;
      }
    }
    // An empty configuration gets the safe default output. A non-empty list
    // with every row disabled is intentional silence and must not silently
    // re-enable the default device behind the UI toggle.
    const bool allDisabled = !sources.empty() && std::none_of(sources.begin(), sources.end(),
                                                              [](const AudioSourceConfig& s) { return s.enabled; });
    if (direct_.empty() && isolationRows.empty() && !allDisabled && backend_->supports(StreamSpec::Kind::Output))
      direct_.push_back({0, "output|default#0", {StreamSpec::Kind::Output, "default", {}}, "Default output", 0b11, 1.0f});

    isolation_.configure(std::move(isolationRows), routes.isolatedExes);
    plannedMixCount_ = mixCountOf(sources);
  }

  void addDirect(size_t row, StreamSpec spec, const AudioSourceConfig& source)
  {
    if (!backend_->supports(spec.kind)) {
      logFormat("[audio][warn] event=row_unsupported row=%zu kind=%s effect=\"track stays silent\"", row,
                source.kind.c_str());
      return;
    }
    direct_.push_back({row, rowKeys_[row], std::move(spec), source.name, audioMixersForRow(row), source.gain});
  }

  const CaptureStream* streamOf(size_t row, const StreamSpec& spec) const
  {
    for (const LiveStream& stream : live_) {
      if (!stream.retiring && stream.row == row && stream.node->spec == spec)
        return stream.node->stream.get();
    }
    return nullptr;
  }

  // Makes live_ match the plan. A running stream is reused for any row that
  // needs the same audio; only the difference is opened and closed.
  void syncStreams()
  {
    std::vector<WantedStream> wanted = direct_;
    for (const auto& stream : isolated_)
      wanted.push_back({stream.configuredIndex, rowKeys_[stream.configuredIndex], stream.spec, stream.name,
                        audioMixersForRow(stream.configuredIndex), gains_[stream.configuredIndex]});

    std::vector<LiveStream> next(wanted.size());
    const auto adopt = [&](bool sameRow) {
      for (size_t i = 0; i < wanted.size(); i++) {
        if (next[i].node)
          continue;
        for (LiveStream& stream : live_) {
          if (!stream.node || stream.node->spec != wanted[i].spec || (sameRow && stream.rowKey != wanted[i].rowKey))
            continue;
          next[i] = std::move(stream);
          next[i].retiring = false;
          stream.node.reset();
          break;
        }
      }
    };
    adopt(true);
    adopt(false);

    std::vector<size_t> opened;
    for (size_t i = 0; i < wanted.size(); i++) {
      LiveStream& stream = next[i];
      stream.row = wanted[i].row;
      stream.rowKey = wanted[i].rowKey;
      stream.mixes = wanted[i].mixes;
      stream.gain = wanted[i].gain;
      if (stream.node)
        continue;
      stream.node = std::make_shared<SourceNode>();
      stream.node->spec = wanted[i].spec;
      stream.node->name = wanted[i].name;
      stream.node->stream = backend_->open(wanted[i].spec, wanted[i].name, stream.node->feed);
      opened.push_back(i);
    }

    const int64_t deadline = mediaNowUs() + kHandoverLimitUs;
    for (LiveStream& old : live_) {
      if (!old.node)
        continue;
      bool replaced = old.retiring;
      for (const size_t i : opened) {
        if (next[i].rowKey != old.rowKey || next[i].node->spec.kind == old.node->spec.kind || old.waiting)
          continue;
        next[i].waiting = true;
        next[i].handoverDeadlineUs = deadline;
        replaced = true;
      }
      if (replaced) {
        old.retiring = true;
        next.push_back(std::move(old));
      } else {
        retired_.push_back(std::move(old.node));
      }
    }
    live_ = std::move(next);
  }

  void finishHandovers()
  {
    const int64_t now = mediaNowUs();
    std::vector<std::string> busyRows;
    for (const LiveStream& stream : live_) {
      if (!stream.waiting || now >= stream.handoverDeadlineUs)
        continue;
      const int64_t since = stream.node->stream ? stream.node->stream->capturingSinceUs() : 0;
      if (!since || now - since < kHandoverSettleUs)
        busyRows.push_back(stream.rowKey);
    }
    const auto busy = [&](const LiveStream& stream) {
      return std::find(busyRows.begin(), busyRows.end(), stream.rowKey) != busyRows.end();
    };
    for (LiveStream& stream : live_) {
      if (stream.waiting && !busy(stream))
        stream.waiting = false;
      if (stream.retiring && !busy(stream))
        retired_.push_back(std::move(stream.node));
    }
    std::erase_if(live_, [](const LiveStream& stream) { return !stream.node; });
  }

  void publish()
  {
    auto graph = std::make_shared<MixGraph>();
    graph->mixCount = plannedMixCount_;
    for (const LiveStream& stream : live_)
      graph->inputs.push_back({stream.node, stream.mixes, stream.waiting ? 0.0f : stream.gain});
    std::shared_ptr<const MixGraph> current;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (dirty_) // newer rows are waiting, perhaps those of a new run; the next pass publishes them
        return;
      current = published_;
    }
    const auto same = [&] {
      return current && current->mixCount == graph->mixCount &&
             std::equal(current->inputs.begin(), current->inputs.end(), graph->inputs.begin(), graph->inputs.end(),
                        [](const MixInput& a, const MixInput& b) {
                          return a.node == b.node && a.mixes == b.mixes && a.gain == b.gain;
                        });
    };
    if (same())
      return;
    std::shared_ptr<const MixGraph> old = std::move(graph);
    std::lock_guard<std::mutex> lock(mutex_);
    if (dirty_)
      return;
    published_.swap(old);
    publishedId_++;
  }

  void stopCapture()
  {
    isolation_.configure({}, {});
    isolated_.clear();
    direct_.clear();
    for (LiveStream& stream : live_)
      retired_.push_back(std::move(stream.node));
    live_.clear();
    std::shared_ptr<const MixGraph> old;
    std::lock_guard<std::mutex> lock(mutex_);
    published_.swap(old);
    publishedId_++;
  }

  void closeRetired()
  {
    // Only graphs share these nodes, and a replaced graph gains no new owners,
    // so a count of one stays one.
    std::erase_if(retired_, [](const std::shared_ptr<SourceNode>& node) { return node.use_count() == 1; });
  }

  void reportStreams()
  {
    for (LiveStream& stream : live_) {
      const SourceNode& node = *stream.node;
      if (node.arrivalTimed && !stream.arrivalTimingReported) {
        stream.arrivalTimingReported = true;
        logFormat("[audio][warn] event=device_timestamps state=unusable source=\"%s\" fallback=arrival_time",
                  node.name.c_str());
      }
      const float delay = node.delayMs;
      if (delay > stream.reportedDelayMs + 1) {
        stream.reportedDelayMs = delay;
        logFormat("[audio][warn] event=late_device source=\"%s\" delay_ms=%.1f "
                  "effect=\"this source is played later, others are unaffected\"",
                  node.name.c_str(), delay);
      }
    }
  }

  const std::unique_ptr<CaptureBackend> backend_;
  std::atomic<int> mixCount_{1};

  // Held only for short, non-blocking sections.
  mutable std::mutex mutex_;
  std::condition_variable mixWake_;
  std::condition_variable controlWake_;
  std::vector<AudioSourceConfig> sources_;
  bool dirty_ = false;
  bool sessionsChanged_ = false;
  bool running_ = false;
  bool quitMix_ = false;
  bool quitControl_ = false;
  uint64_t run_ = 0;
  std::shared_ptr<const MixGraph> published_;
  uint64_t publishedId_ = 0;

  std::recursive_mutex sinkMutex_;
  std::deque<Sink> sinks_; // a sink may add another one while it is called
  int nextSink_ = 1;
  int sinkCount_ = 0;
  bool dispatching_ = false;

  // Control thread only.
  IsolationController isolation_;
  bool capturing_ = false;
  std::vector<WantedStream> direct_;
  std::vector<IsolationController::Wanted> isolated_;
  std::vector<std::string> rowKeys_;
  std::vector<float> gains_;
  int plannedMixCount_ = 1;
  std::vector<LiveStream> live_;
  std::vector<std::shared_ptr<SourceNode>> retired_;

  std::thread control_;
  std::thread mix_;
};

} // namespace

std::unique_ptr<DiagnosticEngine> createEngine(std::unique_ptr<CaptureBackend> backend)
{
  return std::make_unique<Engine>(std::move(backend));
}

std::unique_ptr<AudioEngine> AudioEngine::create()
{
  return createEngine(CaptureBackend::create());
}

} // namespace shard::audio

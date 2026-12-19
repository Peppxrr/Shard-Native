// CaptureBackend on PipeWire.
//
// Devices: an ordinary capture stream that the session manager connects to the
// wanted source, or to what a sink plays. It follows the default device and
// waits for a missing one.
// Applications: a capture stream the session manager leaves alone; Shard links
// the applications' own streams to it, next to their links to the device, so
// they keep playing where they were.
#include "audio/audio_engine.h"
#include "audio/capture_backend.h"
#include "audio/linux/pipewire_daemon.h"
#include "log.h"
#include "media/clock.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <map>
#include <set>
#include <utility>

namespace shard::audio {

namespace {

using pipewire::Daemon;
using pipewire::Graph;
using pipewire::Link;

constexpr int kRate = 48000;
constexpr int64_t kFirstRetryMs = 1000, kLastRetryMs = 30000;

bool isDevice(StreamSpec::Kind kind) { return kind == StreamSpec::Kind::Input || kind == StreamSpec::Kind::Output; }

class PipewireStream final : public CaptureStream, public Daemon::User {
public:
  PipewireStream(Daemon& daemon, StreamSpec spec, std::string name, StreamFeed& feed)
      : daemon_(daemon), spec_(std::move(spec)), name_(std::move(name)), feed_(feed)
  {
    daemon_.add(*this);
  }
  ~PipewireStream() override { daemon_.remove(*this); }

  StreamState state() const override { return state_.load(); }
  uint32_t failures() const override { return failures_.load(); }
  long lastError() const override { return lastError_.load(); }
  int64_t capturingSinceUs() const override { return state() == StreamState::Capturing ? sinceUs_.load() : 0; }

  // ---- loop thread, or with the daemon's lock
  void connected(pw_core* core) override
  {
    core_ = core;
    retryDelayMs_ = kFirstRetryMs;
    open();
  }
  void disconnecting() override
  {
    close();
    core_ = nullptr;
    if (state() != StreamState::Failed)
      noteFailure(-EPIPE);
  }
  void graphChanged(const std::function<const std::vector<AudioProcess>&()>& processes) override
  {
    if (!core_)
      return;
    if (state() == StreamState::Failed) {
      const int64_t wait = retryAtMs_ - mediaNowUs() / 1000;
      if (wait > 0)
        daemon_.again(static_cast<int>(wait));
      else
        open();
    } else if (stream_ && !isDevice(spec_.kind)) {
      relink(processes());
    }
  }

private:
  static PipewireStream& self(void* data) { return *static_cast<PipewireStream*>(data); }

  static void onState(void* data, pw_stream_state, pw_stream_state state, const char* error)
  {
    PipewireStream& stream = self(data);
    switch (state) {
    case PW_STREAM_STATE_PAUSED:
      // Waiting for an application to play something is all in order; a device
      // stream that waits has no device.
      stream.enter(isDevice(stream.spec_.kind) ? StreamState::Starting : StreamState::Capturing);
      if (!isDevice(stream.spec_.kind))
        stream.relink(stream.daemon_.processes());
      break;
    case PW_STREAM_STATE_STREAMING:
      stream.enter(StreamState::Capturing);
      break;
    case PW_STREAM_STATE_ERROR:
      logFormat("[audio][warn] event=stream_error name=\"%s\" error=\"%s\"", stream.name_.c_str(), error ? error : "");
      stream.noteFailure(-EIO);
      break;
    default:
      break;
    }
  }

  // PipeWire's real-time thread: no locks, no allocation, no logging.
  static void onProcess(void* data)
  {
    PipewireStream& stream = self(data);
    while (pw_buffer* buffer = pw_stream_dequeue_buffer(stream.stream_)) {
      const spa_data& block = buffer->buffer->datas[0];
      if (block.data && block.chunk->size)
        stream.push(*buffer, block);
      pw_stream_queue_buffer(stream.stream_, buffer);
    }
  }

  void push(const pw_buffer& buffer, const spa_data& block)
  {
    constexpr uint32_t kFrameBytes = 2 * sizeof(float);
    const uint32_t offset = std::min(block.chunk->offset, block.maxsize);
    const uint32_t frames = std::min(block.chunk->size, block.maxsize - offset) / kFrameBytes;
    if (!frames)
      return;
    pw_time time{};
    pw_stream_get_time_n(stream_, &time, sizeof(time));
    const int64_t cycleNs = buffer.time ? static_cast<int64_t>(buffer.time) : time.now;
    const int64_t delayNs =
        time.rate.denom ? time.delay * 1'000'000'000 * static_cast<int64_t>(time.rate.num) / time.rate.denom : 0;
    CapturePacket packet;
    const bool silent = block.chunk->flags & SPA_CHUNK_FLAG_EMPTY;
    packet.samples = silent ? nullptr : reinterpret_cast<const float*>(static_cast<const uint8_t*>(block.data) + offset);
    packet.frames = frames;
    packet.arrivedAt = mediaSamplesFromUs(static_cast<double>(mediaNowUs()));
    packet.deviceTime = cycleNs > 0;
    packet.capturedAt = cycleNs > 0
                            ? pipewire::captureStart(cycleNs, delayNs, frames, spec_.kind == StreamSpec::Kind::Input)
                            : packet.arrivedAt - frames;
    packet.discontinuity = std::exchange(fresh_, false) || (block.chunk->flags & SPA_CHUNK_FLAG_CORRUPTED);
    feed_.push(packet);
  }

  void enter(StreamState state)
  {
    if (state_.load() == state)
      return;
    if (state == StreamState::Capturing) {
      sinceUs_ = mediaNowUs();
      failures_ = 0;
      retryDelayMs_ = kFirstRetryMs;
    }
    state_ = state;
  }

  void noteFailure(int error)
  {
    lastError_ = error;
    ++failures_;
    state_ = StreamState::Failed;
    retryAtMs_ = mediaNowUs() / 1000 + retryDelayMs_;
    if (core_)
      daemon_.again(static_cast<int>(retryDelayMs_));
    retryDelayMs_ = std::min(retryDelayMs_ * 2, kLastRetryMs);
  }

  void open()
  {
    close();
    fresh_ = true;
    pw_properties* properties =
        pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE,
                          "Production", PW_KEY_NODE_NAME, "shard-capture", PW_KEY_NODE_LATENCY, "1024/48000", nullptr);
    pw_properties_setf(properties, PW_KEY_NODE_DESCRIPTION, "Shard: %s", name_.c_str());
    const bool device = isDevice(spec_.kind);
    if (spec_.kind == StreamSpec::Kind::Output)
      pw_properties_set(properties, PW_KEY_STREAM_CAPTURE_SINK, "true");
    if (device && !spec_.target.empty() && spec_.target != "default") {
      // Rather silence than another device's sound: wait for the chosen one.
      pw_properties_set(properties, PW_KEY_TARGET_OBJECT,
                        daemon_.graph().deviceName(spec_.target, spec_.kind == StreamSpec::Kind::Input).c_str());
      pw_properties_set(properties, "node.dont-fallback", "true");
      pw_properties_set(properties, "node.linger", "true");
    }
    stream_ = pw_stream_new(core_, name_.c_str(), properties);
    if (!stream_)
      return noteFailure(-errno);
    static const pw_stream_events events = [] {
      pw_stream_events e{};
      e.version = PW_VERSION_STREAM_EVENTS;
      e.state_changed = onState;
      e.process = onProcess;
      return e;
    }();
    pw_stream_add_listener(stream_, &listener_, &events, this);

    spa_audio_info_raw info{};
    info.format = SPA_AUDIO_FORMAT_F32;
    info.rate = kRate;
    info.channels = 2;
    info.position[0] = SPA_AUDIO_CHANNEL_FL;
    info.position[1] = SPA_AUDIO_CHANNEL_FR;
    alignas(8) uint8_t storage[1024];
    spa_pod_builder builder;
    spa_pod_builder_init(&builder, storage, sizeof(storage));
    const spa_pod* params[] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &info)};
    int flags = PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS;
    if (device)
      flags |= PW_STREAM_FLAG_AUTOCONNECT;
    const int result =
        pw_stream_connect(stream_, PW_DIRECTION_INPUT, PW_ID_ANY, static_cast<pw_stream_flags>(flags), params, 1);
    if (result < 0) {
      close();
      noteFailure(result);
      return;
    }
    StreamState failed = StreamState::Failed; // unless it got further already
    state_.compare_exchange_strong(failed, StreamState::Starting);
  }

  void close()
  {
    for (auto& [link, proxy] : links_)
      pw_proxy_destroy(proxy);
    links_.clear();
    if (stream_) {
      spa_hook_remove(&listener_);
      pw_stream_destroy(stream_); // waits for the real-time thread
    }
    stream_ = nullptr;
  }

  void relink(const std::vector<AudioProcess>& processes)
  {
    const uint32_t node = pw_stream_get_node_id(stream_);
    if (node == PW_ID_ANY)
      return;
    const auto wanted = daemon_.graph().linksTo(node, daemon_.graph().streamsFor(spec_, processes));
    for (auto it = links_.begin(); it != links_.end();) {
      if (std::binary_search(wanted.begin(), wanted.end(), it->first)) {
        ++it;
        continue;
      }
      pw_proxy_destroy(it->second);
      it = links_.erase(it);
    }
    for (const Link& link : wanted) {
      if (links_.count(link))
        continue;
      pw_properties* properties = pw_properties_new(PW_KEY_OBJECT_LINGER, "false", nullptr);
      pw_properties_setf(properties, PW_KEY_LINK_OUTPUT_NODE, "%u", link.outputNode);
      pw_properties_setf(properties, PW_KEY_LINK_OUTPUT_PORT, "%u", link.outputPort);
      pw_properties_setf(properties, PW_KEY_LINK_INPUT_NODE, "%u", link.inputNode);
      pw_properties_setf(properties, PW_KEY_LINK_INPUT_PORT, "%u", link.inputPort);
      auto* proxy = static_cast<pw_proxy*>(
          pw_core_create_object(core_, "link-factory", PW_TYPE_INTERFACE_Link, PW_VERSION_LINK, &properties->dict, 0));
      pw_properties_free(properties);
      if (proxy)
        links_.emplace(link, proxy);
    }
  }

  Daemon& daemon_;
  const StreamSpec spec_;
  const std::string name_;
  StreamFeed& feed_;

  std::atomic<StreamState> state_{StreamState::Starting};
  std::atomic<uint32_t> failures_{0};
  std::atomic<long> lastError_{0};
  std::atomic<int64_t> sinceUs_{0};

  pw_core* core_ = nullptr;
  pw_stream* stream_ = nullptr;
  spa_hook listener_{};
  std::map<Link, pw_proxy*> links_;
  int64_t retryAtMs_ = 0;
  int64_t retryDelayMs_ = kFirstRetryMs;
  bool fresh_ = true; // real-time thread while the stream runs
};

// Who plays on one output device.
class PipewireScanner final : public SessionScanner, public Daemon::User {
public:
  PipewireScanner(Daemon& daemon, std::string device, std::function<void()> onNewSession)
      : daemon_(daemon), device_(std::move(device)), onNewSession_(std::move(onNewSession))
  {
    daemon_.add(*this);
  }
  ~PipewireScanner() override { daemon_.remove(*this); }

  SessionScan scan() override
  {
    const auto processes = daemon_.processes();
    if (!daemon_.ready(1000)) {
      SessionScan failed;
      failed.reason = "stage=connect error=pipewire_unreachable";
      return failed;
    }
    Daemon::Lock lock(daemon_);
    SessionScan result = daemon_.graph().sessionsOn(device_, processes);
    known_.insert(result.sessions.pids.begin(), result.sessions.pids.end());
    return result;
  }

  void connected(pw_core*) override {}
  void disconnecting() override { known_.clear(); }
  void graphChanged(const std::function<const std::vector<AudioProcess>&()>& processes) override
  {
    const auto sessions = daemon_.graph().sessionsOn(device_, processes()).sessions.pids;
    const bool any = std::any_of(sessions.begin(), sessions.end(), [&](uint32_t pid) { return !known_.count(pid); });
    if (any && onNewSession_)
      onNewSession_();
  }

private:
  Daemon& daemon_;
  const std::string device_;
  const std::function<void()> onNewSession_;
  std::set<uint32_t> known_; // with the daemon's lock
};

class PipewireBackend final : public CaptureBackend {
public:
  bool supports(StreamSpec::Kind) const override { return true; }
  std::unique_ptr<CaptureStream> open(const StreamSpec& spec, const std::string& name, StreamFeed& feed) override
  {
    return std::make_unique<PipewireStream>(Daemon::instance(), spec, name, feed);
  }
  bool processLoopbackSupported() const override { return true; }
  std::unique_ptr<SessionScanner> scanSessions(const std::string& deviceId, std::function<void()> onNewSession) override
  {
    return std::make_unique<PipewireScanner>(Daemon::instance(), deviceId, std::move(onNewSession));
  }
  std::vector<AudioProcess> processes() override { return Daemon::instance().processes(); }
  std::string ownExecutable() const override { return "shardcore"; }
};

} // namespace

std::unique_ptr<CaptureBackend> CaptureBackend::create()
{
  return std::make_unique<PipewireBackend>();
}

nlohmann::json listAudioDevices()
{
  auto& daemon = Daemon::instance();
  auto devices = nlohmann::json::array();
  if (!daemon.ready(1000))
    return devices;
  Daemon::Lock lock(daemon);
  for (const auto& device : daemon.graph().devices())
    devices.push_back({{"id", device.id}, {"name", device.name}, {"isInput", device.input}, {"isVoicemeeter", false}});
  return devices;
}

} // namespace shard::audio

#include "audio/linux/pipewire_daemon.h"

#include "log.h"
#include "platform/linux/process_list.h"

#include <pipewire/extensions/metadata.h>
#include <pipewire/pipewire.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <optional>
#include <string_view>
#include <utility>

namespace shard::audio::pipewire {

namespace {

constexpr int kReconnectMs = 2000;
// Starting an application brings a dozen registry events within a moment.
constexpr int kSettleMs = 30;

Properties lookup(const spa_dict* dict)
{
  return [dict](const char* key) -> const char* { return dict ? spa_dict_lookup(dict, key) : nullptr; };
}

} // namespace

struct Daemon::Events {
  static Daemon& self(void* data) { return *static_cast<Daemon*>(data); }

  static void coreDone(void* data, uint32_t id, int)
  {
    Daemon& daemon = self(data);
    if (id != PW_ID_CORE || daemon.complete_)
      return;
    // The first answer comes after all objects were listed, the second after
    // the nodes bound meanwhile have described themselves.
    if (++daemon.syncs_ < 2) {
      pw_core_sync(daemon.core_, PW_ID_CORE, 0);
      return;
    }
    daemon.complete_ = true;
    pw_thread_loop_signal(daemon.loop_, false);
  }
  static void coreError(void* data, uint32_t id, int, int res, const char* message)
  {
    logFormat("[audio][warn] event=pipewire_error object=%u error=%d message=\"%s\"", id, -res, message ? message : "");
    if (id != PW_ID_CORE || res != -EPIPE)
      return;
    // Nothing may be destroyed inside its own event.
    self(data).broken_ = true;
    self(data).schedule(1);
  }
  static void global(void* data, uint32_t id, uint32_t, const char* type, uint32_t, const spa_dict* props)
  {
    self(data).onGlobal(id, type ? type : "", lookup(props));
  }
  static void globalRemove(void* data, uint32_t id) { self(data).onGlobalRemoved(id); }
  static void nodeInfo(void* data, const pw_node_info* info)
  {
    auto& node = *static_cast<BoundNode*>(data);
    if (node.daemon->graph_.describe(node.id, lookup(info->props), info->state == PW_NODE_STATE_RUNNING))
      node.daemon->changed();
  }
  static int metadataProperty(void* data, uint32_t subject, const char* key, const char*, const char* value)
  {
    if (subject == PW_ID_CORE && key && self(data).graph_.setDefault(key, value))
      self(data).changed();
    return 0;
  }
  static void timer(void* data, uint64_t) { self(data).onTimer(); }

  static const pw_core_events& core()
  {
    static const pw_core_events events = [] {
      pw_core_events e{};
      e.version = PW_VERSION_CORE_EVENTS;
      e.done = coreDone;
      e.error = coreError;
      return e;
    }();
    return events;
  }
  static const pw_registry_events& registry()
  {
    static const pw_registry_events events = [] {
      pw_registry_events e{};
      e.version = PW_VERSION_REGISTRY_EVENTS;
      e.global = global;
      e.global_remove = globalRemove;
      return e;
    }();
    return events;
  }
  static const pw_node_events& node()
  {
    static const pw_node_events events = [] {
      pw_node_events e{};
      e.version = PW_VERSION_NODE_EVENTS;
      e.info = nodeInfo;
      return e;
    }();
    return events;
  }
  static const pw_metadata_events& metadata()
  {
    static const pw_metadata_events events = [] {
      pw_metadata_events e{};
      e.version = PW_VERSION_METADATA_EVENTS;
      e.property = metadataProperty;
      return e;
    }();
    return events;
  }
};

Daemon& Daemon::instance()
{
  static Daemon daemon;
  return daemon;
}

Daemon::Daemon() : processes_(std::make_unique<platform::ProcessList>())
{
  pw_init(nullptr, nullptr);
  loop_ = pw_thread_loop_new("shard-audio", nullptr);
  context_ = loop_ ? pw_context_new(pw_thread_loop_get_loop(loop_), nullptr, 0) : nullptr;
  timer_ = context_ ? pw_loop_add_timer(pw_thread_loop_get_loop(loop_), Events::timer, this) : nullptr;
  if (!timer_ || pw_thread_loop_start(loop_) < 0) {
    logLine("[audio][error] event=pipewire_unavailable reason=client_library effect=\"recordings have silent audio tracks\"");
    return;
  }
  Lock lock(*this);
  connect();
}

Daemon::~Daemon()
{
  if (loop_)
    pw_thread_loop_stop(loop_);
  disconnect();
  if (timer_)
    pw_loop_destroy_source(pw_thread_loop_get_loop(loop_), timer_);
  if (context_)
    pw_context_destroy(context_);
  if (loop_)
    pw_thread_loop_destroy(loop_);
}

Daemon::Lock::Lock(Daemon& daemon) : loop_(daemon.loop_)
{
  if (loop_)
    pw_thread_loop_lock(loop_);
}

Daemon::Lock::~Lock()
{
  if (loop_)
    pw_thread_loop_unlock(loop_);
}

void Daemon::schedule(int milliseconds)
{
  timespec delay{};
  delay.tv_sec = milliseconds / 1000;
  delay.tv_nsec = static_cast<long>(milliseconds % 1000) * 1'000'000;
  pw_loop_update_timer(pw_thread_loop_get_loop(loop_), timer_, &delay, nullptr, false);
}

void Daemon::connect()
{
  core_ = pw_context_connect(context_, pw_properties_new(PW_KEY_APP_NAME, "Shard", PW_KEY_APP_ID, "com.shard.app", nullptr), 0);
  if (!core_) {
    if (!absenceReported_)
      logFormat("[audio][warn] event=pipewire_unavailable reason=no_daemon errno=%d effect=\"silent audio tracks until "
                "PipeWire runs\"",
                errno);
    absenceReported_ = true;
    schedule(kReconnectMs);
    return;
  }
  absenceReported_ = false;
  syncs_ = 0;
  pw_core_add_listener(core_, &coreListener_, &Events::core(), this);
  registry_ = pw_core_get_registry(core_, PW_VERSION_REGISTRY, 0);
  if (registry_)
    pw_registry_add_listener(registry_, &registryListener_, &Events::registry(), this);
  pw_core_sync(core_, PW_ID_CORE, 0);
  for (User* user : users_)
    user->connected(core_);
}

void Daemon::disconnect()
{
  if (!core_)
    return;
  for (User* user : users_)
    user->disconnecting();
  for (auto& [id, node] : bound_) {
    spa_hook_remove(&node->listener);
    pw_proxy_destroy(node->proxy);
  }
  bound_.clear();
  if (metadata_) {
    spa_hook_remove(&metadataListener_);
    pw_proxy_destroy(metadata_);
    metadata_ = nullptr;
  }
  if (registry_) {
    spa_hook_remove(&registryListener_);
    pw_proxy_destroy(reinterpret_cast<pw_proxy*>(registry_));
    registry_ = nullptr;
  }
  spa_hook_remove(&coreListener_);
  pw_core_disconnect(core_);
  core_ = nullptr;
  graph_ = {};
  complete_ = false;
}

void Daemon::add(User& user)
{
  Lock lock(*this);
  users_.push_back(&user);
  if (core_)
    user.connected(core_);
}

void Daemon::remove(User& user)
{
  Lock lock(*this);
  std::erase(users_, &user);
  if (core_)
    user.disconnecting();
}

bool Daemon::ready(int timeoutMs)
{
  if (!loop_)
    return false;
  Lock lock(*this);
  timespec until{};
  pw_thread_loop_get_time(loop_, &until, int64_t{timeoutMs} * 1'000'000);
  while (core_ && !complete_)
    if (pw_thread_loop_timed_wait_full(loop_, &until) != 0)
      break;
  return complete_;
}

void Daemon::onGlobal(uint32_t id, const char* type, const Properties& properties)
{
  constexpr std::string_view kPrefix = PW_TYPE_INFO_INTERFACE_BASE;
  std::string_view name = type;
  if (!name.starts_with(kPrefix))
    return;
  name.remove_prefix(kPrefix.size());
  if (graph_.add(id, name, properties))
    changed();
  if (Graph::wantsDescription(name, properties)) {
    auto node = std::make_unique<BoundNode>();
    node->daemon = this;
    node->id = id;
    node->proxy = static_cast<pw_proxy*>(pw_registry_bind(registry_, id, PW_TYPE_INTERFACE_Node, PW_VERSION_NODE, 0));
    if (node->proxy) {
      pw_node_add_listener(reinterpret_cast<pw_node*>(node->proxy), &node->listener, &Events::node(), node.get());
      bound_[id] = std::move(node);
    }
  } else if (name == "Metadata" && !metadata_) {
    const char* which = properties(PW_KEY_METADATA_NAME);
    if (!which || std::strcmp(which, "default") != 0)
      return;
    metadata_ = static_cast<pw_proxy*>(pw_registry_bind(registry_, id, PW_TYPE_INTERFACE_Metadata, PW_VERSION_METADATA, 0));
    metadataId_ = id;
    if (metadata_)
      pw_metadata_add_listener(reinterpret_cast<pw_metadata*>(metadata_), &metadataListener_, &Events::metadata(), this);
  }
}

void Daemon::onGlobalRemoved(uint32_t id)
{
  if (const auto node = bound_.find(id); node != bound_.end()) {
    spa_hook_remove(&node->second->listener);
    pw_proxy_destroy(node->second->proxy);
    bound_.erase(node);
  }
  if (metadata_ && id == metadataId_) {
    spa_hook_remove(&metadataListener_);
    pw_proxy_destroy(metadata_);
    metadata_ = nullptr;
  }
  if (graph_.remove(id))
    changed();
}

void Daemon::changed()
{
  if (std::exchange(graphDirty_, true) || broken_)
    return;
  schedule(kSettleMs);
}

void Daemon::again(int milliseconds)
{
  again_ = true;
  if (!graphDirty_ && !broken_)
    schedule(std::max(milliseconds, 1));
}

void Daemon::onTimer()
{
  if (std::exchange(broken_, false)) {
    logLine("[audio][warn] event=pipewire_lost action=reconnect");
    disconnect();
    graphDirty_ = again_ = false;
    schedule(kReconnectMs);
    return;
  }
  if (!core_) {
    connect();
    return;
  }
  const bool wanted = std::exchange(again_, false);
  if (!std::exchange(graphDirty_, false) && !wanted)
    return;
  std::optional<std::vector<AudioProcess>> snapshot;
  const auto processes = [&]() -> const std::vector<AudioProcess>& {
    if (!snapshot)
      snapshot = this->processes();
    return *snapshot;
  };
  for (User* user : users_)
    user->graphChanged(processes);
}

std::vector<AudioProcess> Daemon::processes()
{
  std::lock_guard<std::mutex> lock(processesMutex_);
  std::vector<AudioProcess> out;
  for (auto& process : processes_->take())
    out.push_back({process.pid, process.parentPid, std::move(process.exe), process.startTicks});
  return out;
}

} // namespace shard::audio::pipewire

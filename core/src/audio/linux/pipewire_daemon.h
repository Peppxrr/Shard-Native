// The process' connection to PipeWire: one loop thread, the registry mirrored
// into a Graph, and a new connection after the daemon was restarted.
//
// The daemon calls its users on the loop thread. From any other thread, hold
// the Lock while touching the graph or PipeWire objects.
#pragma once

#include "audio/linux/audio_graph.h"

#include <spa/utils/hook.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct pw_context;
struct pw_core;
struct pw_proxy;
struct pw_registry;
struct pw_thread_loop;
struct spa_source;

namespace shard::platform {
class ProcessList;
}

namespace shard::audio::pipewire {

class Daemon {
public:
  // Everything that has to be made anew with each connection.
  class User {
  public:
    virtual ~User() = default;
    virtual void connected(pw_core* core) = 0;
    virtual void disconnecting() = 0; // destroy every PipeWire object now
    // Several changes in a row come as one. `processes` takes a snapshot of the
    // running programs on its first use and shares it between all users.
    virtual void graphChanged(const std::function<const std::vector<AudioProcess>&()>& processes) = 0;
  };

  static Daemon& instance();
  ~Daemon();

  class Lock {
  public:
    explicit Lock(Daemon& daemon);
    ~Lock();
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

  private:
    pw_thread_loop* loop_;
  };

  // Calls connected() right away when there is a connection.
  void add(User& user);
  void remove(User& user);

  // Waits for the first full picture of the graph. False without a daemon.
  bool ready(int timeoutMs);
  // With the Lock held, or on the loop thread.
  const Graph& graph() const { return graph_; }
  // graphChanged() once more after this time, even if nothing changes.
  void again(int milliseconds);

  // Any thread; takes a fresh snapshot.
  std::vector<AudioProcess> processes();

private:
  struct Events;
  struct BoundNode {
    Daemon* daemon = nullptr;
    uint32_t id = 0;
    pw_proxy* proxy = nullptr;
    spa_hook listener{};
  };

  Daemon();
  void connect();
  void disconnect();
  void onGlobal(uint32_t id, const char* type, const Properties& properties);
  void onGlobalRemoved(uint32_t id);
  void changed();
  void onTimer();
  void schedule(int milliseconds);

  pw_thread_loop* loop_ = nullptr;
  pw_context* context_ = nullptr;
  spa_source* timer_ = nullptr;

  // Loop thread or Lock.
  pw_core* core_ = nullptr;
  pw_registry* registry_ = nullptr;
  pw_proxy* metadata_ = nullptr;
  uint32_t metadataId_ = 0;
  spa_hook coreListener_{}, registryListener_{}, metadataListener_{};
  std::map<uint32_t, std::unique_ptr<BoundNode>> bound_;
  std::vector<User*> users_;
  Graph graph_;
  int syncs_ = 0; // answered since the connection was made
  bool complete_ = false;
  bool broken_ = false;
  bool graphDirty_ = false;
  bool again_ = false;
  bool absenceReported_ = false;

  std::mutex processesMutex_;
  std::unique_ptr<platform::ProcessList> processes_;
};

} // namespace shard::audio::pipewire

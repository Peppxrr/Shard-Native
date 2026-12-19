// The capturing side of obs-vkcapture: games whose Vulkan or OpenGL calls pass
// through its library connect here and hand over the picture they draw. One
// thread for the whole process, so a connection survives the capture source.
#pragma once

#include "capture/linux/vkcapture_protocol.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace shard::capture::vkcapture {

// A picture the game shares. Closes its file descriptors at the end.
struct SharedPicture {
  SharedPicture() = default;
  ~SharedPicture();
  SharedPicture(const SharedPicture&) = delete;
  SharedPicture& operator=(const SharedPicture&) = delete;

  uint64_t number = 0;
  Texture texture;
  bool systemMemory = false; // to be read with the CPU
};

// The library of obs-vkcapture a process has loaded: "vulkan", "opengl" or "";
// null when the process cannot be looked at.
const char* loadedApi(uint32_t pid);

class Server {
public:
  static Server& instance();
  ~Server();

  // ---- control threads
  // The game to get a picture from; pid 0 and an empty name for none. `device`
  // is the GPU that will read it.
  void setTarget(uint32_t pid, const std::string& exe, const DeviceUuid& device);
  // Ask a game again that shared nothing usable.
  void retry();
  // "" or why nothing can be captured although the game has the library.
  std::string problem() const;
  // The API of the game that is being captured.
  std::string api() const;

  // ---- render thread
  // The current picture into `out`. Leaves `out` alone when the server is busy.
  void current(std::shared_ptr<const SharedPicture>& out) const;
  // The GPU cannot read picture `number`.
  void unusable(uint64_t number);

private:
  struct Connection {
    Client client; // without a name until the game introduced itself
    int socket = -1;
    std::string api;
    std::vector<uint8_t> received;
    std::vector<int> descriptors;
  };

  Server() = default;
  void run();
  bool listen();
  void accept();
  bool receive(Connection& connection); // false: hang up
  bool handle(Connection& connection);
  void converse(int64_t nowMs);
  void hangUp(uint64_t id);
  bool sendControl(const Connection& connection, bool capturing);
  Connection* find(uint64_t id);
  void publish(std::shared_ptr<const SharedPicture> picture);
  void wake();

  // Server thread only.
  int listener_ = -1;
  int64_t listenAgainMs_ = 0;
  std::vector<Connection> connections_;
  uint64_t clients_ = 0;
  uint64_t pictures_ = 0;
  uint64_t active_ = 0; // connection id; 0 for none
  Exchange exchange_;
  bool gaveUp_ = false;

  int wakeFd_ = -1;
  std::thread thread_;
  std::atomic<uint64_t> unusable_{0};

  mutable std::mutex mutex_;
  bool stopping_ = false;
  bool retry_ = false;
  struct {
    uint32_t pid = 0;
    std::string exe;
    DeviceUuid device{};
  } target_;
  std::string problem_;
  std::string api_;
  std::shared_ptr<const SharedPicture> picture_;
};

} // namespace shard::capture::vkcapture

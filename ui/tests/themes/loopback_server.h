// A web server inside of the test, on 127.0.0.1 only. Answers without TLS and as
// badly as a test wants.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace themetest {

class LoopbackServer {
public:
  class Client {
  public:
    // False when the other side has gone or the test is over.
    bool send(std::string_view text);
    // Sends a byte of `text` every 20 ms, over and over, until the other side goes.
    void drip(std::string_view text);
    // Waits until the other side goes.
    void hold();

  private:
    friend class LoopbackServer;
    Client(LoopbackServer& server, uintptr_t socket) : server_(server), socket_(socket) {}
    bool gone(int milliseconds);
    LoopbackServer& server_;
    uintptr_t socket_;
  };

  // `answer` runs on a thread of its own for every request, which is read then.
  explicit LoopbackServer(std::function<void(Client&)> answer);
  ~LoopbackServer();
  LoopbackServer(const LoopbackServer&) = delete;
  LoopbackServer& operator=(const LoopbackServer&) = delete;

  uint16_t port() const { return port_; }
  // First line and headers of each connection so far.
  std::vector<std::string> requests();

private:
  void accept();

  std::function<void(Client&)> answer_;
  uintptr_t socket_ = 0;
  uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::mutex mutex_;
  std::vector<std::string> requests_;
  std::vector<std::thread> clients_;
  std::thread thread_;
};

// "10.0.0.1" or "fe80::1" as bytes; empty if it is neither.
std::vector<uint8_t> addressBytes(const char* text);

} // namespace themetest

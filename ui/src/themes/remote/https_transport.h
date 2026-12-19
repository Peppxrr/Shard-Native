// The only place where the theme engine touches the network.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui::themes {

// Made by parseHttpsUrl() only, which checks every part.
struct HttpsUrl {
  std::string host; // lower case name
  std::string path; // "/a/b.css?v=2", percent-encoded

  std::string text() const { return "https://" + host + path; }
};

struct HttpsResponse {
  int status = 0;
  std::string location; // of a redirect, as sent
  std::string body;     // only for status 200
};

struct HttpsLimits {
  size_t bytes = 0;                  // of the body
  std::chrono::milliseconds time{0}; // for everything, from the name to the last byte
};

class HttpsTransport {
public:
  virtual ~HttpsTransport() = default;
  // One GET on port 443 with the server's certificate checked. Sends no
  // cookies, no credentials and no referrer, and does not follow redirects.
  // Never connects to an address of the local network, whatever the name says;
  // only the proxy of the system may be there.
  // Throws std::runtime_error, also when a limit is reached. Runs on a worker
  // thread and gives up at once when `cancelled` is set. `received` counts the
  // bytes of the body, also of one that was not finished.
  virtual HttpsResponse get(const HttpsUrl& url, HttpsLimits limits, const std::atomic<bool>& cancelled, size_t& received) = 0;
};

// WinHTTP on Windows, libcurl on Linux.
std::unique_ptr<HttpsTransport> createHttpsTransport();

// The same code for tests with a server on this PC: without TLS and on another
// port. Only a test can ask for this; a theme has no say in any of it.
struct LoopbackTransport {
  uint16_t port = 0;
  bool allowLocal = true; // may connect to the local network after all
  std::string proxy;      // "127.0.0.1:8080"; empty: none, whatever the system has
  std::optional<std::vector<std::string>> addresses; // where every name leads; otherwise what the system says
};
std::unique_ptr<HttpsTransport> createLoopbackTransport(LoopbackTransport settings);

} // namespace shard::ui::themes

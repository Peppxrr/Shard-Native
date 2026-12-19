#pragma once

// HTTP downloads through WinHTTP, for the proxy settings of Windows, timeouts
// and a way to stop. Velopack's built-in client has none of these.

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>

namespace shard::update {

class HttpError : public std::runtime_error {
public:
  HttpError(const std::string& message, int status = 0) : std::runtime_error(message), status_(status) {}
  int status() const { return status_; } // 0 when there was no answer

private:
  int status_;
};

struct HttpTimeouts {
  int connectMs = 15000;
  // Without any data for this long the download has stopped.
  int receiveMs = 30000;
};

// One request at a time. cancel() may come from any thread.
class HttpClient {
public:
  explicit HttpClient(const std::string& userAgent, HttpTimeouts timeouts = {});
  ~HttpClient();
  HttpClient(const HttpClient&) = delete;
  HttpClient& operator=(const HttpClient&) = delete;

  std::string get(const std::string& url, size_t maxBytes);
  // Writes exactly `size` bytes or throws and removes the file.
  void download(const std::string& url, const std::filesystem::path& to, uint64_t size,
                const std::function<void(uint64_t)>& received);
  // Ends the running request and makes every later one fail.
  void cancel();

private:
  void request(const std::string& url, uint64_t maxBytes, const std::function<void(const char*, size_t)>& data);

  void* session_ = nullptr;
  std::mutex mutex_;
  void* active_ = nullptr; // the request cancel() may close
  bool cancelled_ = false;
};

} // namespace shard::update

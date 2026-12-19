// Pictures, fonts and style sheets a theme takes from the web. Everything goes
// through here: https only, limited in size and time, kept on disk. What comes
// back is data for the decoders of the app and is never run.
#pragma once

#include "themes/remote/https_transport.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace shard::ui::themes {

enum class RemoteKind {
  Sheet, // CSS
  Asset  // a picture or a font
};

// Complete https addresses of public hosts. No other scheme, port, user name,
// IP address or name of the local network.
std::optional<HttpsUrl> parseHttpsUrl(std::string_view text);

// What a theme may still take from the web, all its files together. Whatever was
// received counts, also if it was of no use, and so do copies from the disk.
struct RemoteBudget {
  size_t bytes = 64 * 1024 * 1024;
  std::chrono::milliseconds time = std::chrono::seconds(60);
};

class RemoteFiles {
public:
  // `clock` gives epoch milliseconds.
  RemoteFiles(std::filesystem::path folder, std::unique_ptr<HttpsTransport> transport, std::function<int64_t()> clock);

  // What is on disk, however old. Never uses the network. Any thread.
  std::optional<std::string> cached(const std::string& url, RemoteKind kind) const;
  // From the disk if it is recent, otherwise from the web. If that fails an old
  // copy will do; without one it throws std::runtime_error. Worker thread.
  std::string fetch(const std::string& url, RemoteKind kind, RemoteBudget& budget, const std::atomic<bool>& cancelled);

  // Deletes the files that were not used for longest until all together are
  // small enough, and what was left behind half written.
  void trim() const;

private:
  struct Copy {
    std::string body;
    int64_t savedMs = 0;
  };
  std::filesystem::path file(const std::string& url) const;
  std::optional<Copy> load(const std::string& url, RemoteKind kind) const;
  std::string download(const std::string& url, RemoteKind kind, RemoteBudget& budget, const std::atomic<bool>& cancelled) const;

  std::filesystem::path folder_;
  std::unique_ptr<HttpsTransport> transport_;
  std::function<int64_t()> clock_;
};

} // namespace shard::ui::themes

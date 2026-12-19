// A server for tests that exists only in memory.
#pragma once

#include "themes/remote/https_transport.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace themetest {

class FakeTransport final : public shard::ui::themes::HttpsTransport {
public:
  struct Server {
    std::mutex mutex; // for `pages` and `requests` while a worker downloads
    std::map<std::string, shard::ui::themes::HttpsResponse> pages; // anything else is 404
    bool careless = false; // sends more than it may
    std::vector<std::string> requests;
    std::vector<shard::ui::themes::HttpsLimits> limits;
  };

  explicit FakeTransport(Server& server) : server_(server) {}

  shard::ui::themes::HttpsResponse get(const shard::ui::themes::HttpsUrl& url, shard::ui::themes::HttpsLimits limits, const std::atomic<bool>& cancelled, size_t& received) override
  {
    if (cancelled)
      throw std::runtime_error("cancelled");
    const std::lock_guard lock(server_.mutex);
    server_.requests.push_back(url.text());
    server_.limits.push_back(limits);
    const auto page = server_.pages.find(url.text());
    if (page == server_.pages.end())
      return {404, "", ""};
    received += std::min(page->second.body.size(), limits.bytes + 1);
    if (page->second.body.size() > limits.bytes && !server_.careless)
      throw std::runtime_error("The file is too large.");
    return page->second;
  }

private:
  Server& server_;
};

} // namespace themetest

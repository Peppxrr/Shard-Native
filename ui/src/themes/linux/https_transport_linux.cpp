#include "themes/remote/https_transport.h"

#include "themes/remote/public_address.h"

#include <curl/curl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <mutex>
#include <optional>
#include <stdexcept>

namespace shard::ui::themes {

namespace {

struct Transfer {
  HttpsResponse response;
  size_t limit = 0;
  size_t* received = nullptr;
  const std::atomic<bool>* cancelled = nullptr;
  uint16_t port = 443;
  bool allowLocal = false;
  bool tooLarge = false, refused = false;
};

size_t receive(char* data, size_t size, size_t count, void* user)
{
  auto& transfer = *static_cast<Transfer*>(user);
  const size_t bytes = size * count;
  *transfer.received += bytes;
  if (transfer.response.body.size() + bytes > transfer.limit) {
    transfer.tooLarge = true;
    return 0; // ends the transfer
  }
  transfer.response.body.append(data, bytes);
  return bytes;
}

int progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
  return static_cast<Transfer*>(user)->cancelled->load(std::memory_order_relaxed) ? 1 : 0;
}

// curl hands over the very address it is about to use, so a name that leads
// somewhere else each time is no way around this. Servers are always on port
// 443; another port is that of the proxy, which looks for the server itself.
curl_socket_t openSocket(void* user, curlsocktype purpose, curl_sockaddr* address)
{
  auto& transfer = *static_cast<Transfer*>(user);
  const auto allowed = [&] {
    if (purpose != CURLSOCKTYPE_IPCXN)
      return false;
    if (address->family == AF_INET) {
      const auto& in = reinterpret_cast<const sockaddr_in&>(address->addr);
      return ntohs(in.sin_port) != transfer.port || isPublicAddress({reinterpret_cast<const uint8_t*>(&in.sin_addr), 4});
    }
    const auto& in = reinterpret_cast<const sockaddr_in6&>(address->addr);
    return address->family == AF_INET6 && (ntohs(in.sin6_port) != transfer.port || isPublicAddress({reinterpret_cast<const uint8_t*>(&in.sin6_addr), 16}));
  };
  if (!transfer.allowLocal && !allowed()) {
    transfer.refused = true;
    return CURL_SOCKET_BAD;
  }
  return ::socket(address->family, address->socktype | SOCK_CLOEXEC, address->protocol);
}

class CurlTransport final : public HttpsTransport {
public:
  // Without `test` it is the one for themes.
  explicit CurlTransport(std::optional<LoopbackTransport> test) : test_(std::move(test))
  {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
  }

  HttpsResponse get(const HttpsUrl& url, HttpsLimits limits, const std::atomic<bool>& cancelled, size_t& received) override
  {
    const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), &curl_easy_cleanup);
    if (!handle)
      throw std::runtime_error("The server cannot be reached.");
    CURL* curl = handle.get();
    struct Names {
      curl_slist* list = nullptr;
      ~Names() { curl_slist_free_all(list); }
    } names;
    Transfer transfer;
    transfer.limit = limits.bytes;
    transfer.received = &received;
    transfer.cancelled = &cancelled;
    if (limits.time.count() <= 0)
      throw std::runtime_error("The server did not answer in time."); // curl reads 0 as "no limit"
    // A fresh handle has no cookies, credentials or referrer, and curl checks
    // certificate and host name unless told otherwise.
    curl_easy_setopt(curl, CURLOPT_URL, test_ ? ("http://" + url.host + ":" + std::to_string(test_->port) + url.path).c_str() : url.text().c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, test_ ? "http" : "https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, static_cast<long>(test_ ? CURLPROTO_HTTP : CURLPROTO_HTTPS));
#endif
    if (test_) {
      transfer.port = test_->port;
      transfer.allowLocal = test_->allowLocal;
      curl_easy_setopt(curl, CURLOPT_PROXY, test_->proxy.c_str());
      if (test_->addresses && !test_->addresses->empty()) {
        std::string entry = url.host + ":" + std::to_string(test_->port);
        for (const std::string& address : *test_->addresses)
          entry += (&address == &test_->addresses->front() ? ":" : ",") + (address.find(':') == std::string::npos ? address : "[" + address + "]");
        names.list = curl_slist_append(nullptr, entry.c_str());
        curl_easy_setopt(curl, CURLOPT_RESOLVE, names.list);
      }
    }
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, &openSocket);
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
    curl_easy_setopt(curl, CURLOPT_NETRC, static_cast<long>(CURL_NETRC_IGNORED));
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Shard");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(limits.time.count()));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L); // it runs on a worker thread
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, &progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &transfer);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    const CURLcode result = curl_easy_perform(curl);
    if (transfer.tooLarge)
      throw std::runtime_error("The file is too large.");
    if (cancelled.load(std::memory_order_relaxed))
      throw std::runtime_error("Cancelled.");
    if (transfer.refused && result != CURLE_OK)
      throw std::runtime_error("The address leads into the local network.");
    if (result == CURLE_PEER_FAILED_VERIFICATION)
      throw std::runtime_error("The server has no valid certificate.");
    if (result == CURLE_OPERATION_TIMEDOUT)
      throw std::runtime_error("The server did not answer in time.");
    if (result != CURLE_OK)
      throw std::runtime_error(std::string("The server cannot be reached (") + curl_easy_strerror(result) + ").");

    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    transfer.response.status = static_cast<int>(status);
    if (status != 200) {
      transfer.response.body.clear();
      // Where curl would go next, already complete.
      const char* location = nullptr;
      if (curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &location) == CURLE_OK && location)
        transfer.response.location = location;
    }
    return std::move(transfer.response);
  }

private:
  std::optional<LoopbackTransport> test_;
};

} // namespace

std::unique_ptr<HttpsTransport> createHttpsTransport() { return std::make_unique<CurlTransport>(std::nullopt); }
std::unique_ptr<HttpsTransport> createLoopbackTransport(LoopbackTransport settings) { return std::make_unique<CurlTransport>(std::move(settings)); }

} // namespace shard::ui::themes

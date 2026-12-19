#include "themes/remote/https_transport.h"

#include "platform/windows/win_util.h"
#include "themes/remote/public_address.h"

#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>

#include <winhttp.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace shard::ui::themes {

namespace {

constexpr const char* kTooLate = "The server did not answer in time.";
constexpr const char* kLocal = "The address leads into the local network.";
constexpr DWORD kConnectMs = 3000; // for one address of a server

struct CannotConnect : std::runtime_error {
  using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(DWORD code)
{
  if (code == ERROR_WINHTTP_SECURE_FAILURE)
    throw std::runtime_error("The server has no valid certificate.");
  if (code == ERROR_WINHTTP_TIMEOUT)
    throw CannotConnect(kTooLate);
  throw CannotConnect("The server cannot be reached (" + std::to_string(code) + ").");
}

void require(BOOL ok)
{
  if (!ok)
    fail(GetLastError());
}

class Internet {
public:
  explicit Internet(HINTERNET handle) : handle_(handle) { require(handle != nullptr); }
  ~Internet() { WinHttpCloseHandle(handle_); }
  Internet(const Internet&) = delete;
  Internet& operator=(const Internet&) = delete;
  operator HINTERNET() const { return handle_; }

private:
  HINTERNET handle_;
};

void setOption(HINTERNET handle, DWORD option, DWORD value) { require(WinHttpSetOption(handle, option, &value, sizeof(value))); }

// "1.2.3.4", "2a00::1" or "[2a00::1]".
bool isPublic(std::wstring text)
{
  if (text.starts_with(L'[') && text.ends_with(L']'))
    text = text.substr(1, text.size() - 2);
  std::array<uint8_t, 4> four{};
  if (InetPtonW(AF_INET, text.c_str(), four.data()) == 1)
    return isPublicAddress(four);
  std::array<uint8_t, 16> sixteen{};
  return InetPtonW(AF_INET6, text.c_str(), sixteen.data()) == 1 && isPublicAddress(sixteen);
}

// How long something may still take, and whether anyone still wants it.
struct Patience {
  ULONGLONG end;
  const std::atomic<bool>& cancelled;

  // Milliseconds until the next look at `cancelled`.
  DWORD next() const
  {
    if (cancelled.load(std::memory_order_relaxed))
      throw std::runtime_error("Cancelled.");
    const ULONGLONG now = GetTickCount64();
    if (now >= end)
      throw std::runtime_error(kTooLate);
    return static_cast<DWORD>(std::min<ULONGLONG>(end - now, 50));
  }
};

// The addresses of a server in the order the system would try them. None when it
// does not know the name, which is normal behind some proxies.
std::vector<std::wstring> addressesOf(const std::wstring& host, const Patience& patience)
{
  struct Event {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Event() { CloseHandle(handle); }
  } done;
  struct Found {
    ADDRINFOEXW* first = nullptr;
    ~Found() { FreeAddrInfoExW(first); }
  } found;
  ADDRINFOEXW hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  OVERLAPPED overlapped{};
  overlapped.hEvent = done.handle;
  HANDLE cancel = nullptr;
  int result = GetAddrInfoExW(host.c_str(), nullptr, NS_DNS, nullptr, &hints, &found.first, nullptr, &overlapped, nullptr, &cancel);
  if (result == WSA_IO_PENDING) {
    try {
      while (WaitForSingleObject(done.handle, patience.next()) == WAIT_TIMEOUT) {
      }
    } catch (...) {
      // It writes into the variables above until it has stopped.
      GetAddrInfoExCancel(&cancel);
      WaitForSingleObject(done.handle, INFINITE);
      throw;
    }
    result = GetAddrInfoExOverlappedResult(&overlapped);
  }
  std::vector<std::wstring> out;
  for (const ADDRINFOEXW* one = result == NO_ERROR ? found.first : nullptr; one; one = one->ai_next) {
    wchar_t text[INET6_ADDRSTRLEN];
    const void* bytes = one->ai_family == AF_INET    ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in*>(one->ai_addr)->sin_addr)
                        : one->ai_family == AF_INET6 ? static_cast<const void*>(&reinterpret_cast<const sockaddr_in6*>(one->ai_addr)->sin6_addr)
                                                     : nullptr;
    if (bytes && InetNtopW(one->ai_family, bytes, text, std::size(text)))
      out.emplace_back(text);
  }
  return out;
}

enum class Route {
  Proxy,       // through the proxy of the system; stops when it has none for this server
  Direct,      // to addresses on the internet only
  DirectLocal, // to any address, for tests
};

// One request, which WinHTTP works on by itself. Waiting for it can stop at any
// time; a call that waits inside of WinHTTP could not, because a server that
// sends a byte now and then never runs into its time limits.
class Request {
public:
  Request(HINTERNET handle, std::wstring host, Route route) : handle_(handle), shared_(std::make_shared<Shared>())
  {
    require(handle != nullptr);
    shared_->host = std::move(host);
    shared_->route = route;
    // WinHTTP may still write into it after this object is gone. The last thing
    // it reports is that the handle is closed.
    auto* kept = new std::shared_ptr<Shared>(shared_);
    auto context = reinterpret_cast<DWORD_PTR>(kept);
    if (!WinHttpSetOption(handle_, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
        WinHttpSetStatusCallback(handle_, &Request::report,
                                 WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES | WINHTTP_CALLBACK_FLAG_RESOLVE_NAME | WINHTTP_CALLBACK_FLAG_CONNECT_TO_SERVER,
                                 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
      delete kept;
      WinHttpCloseHandle(handle_);
      throw std::runtime_error("The server cannot be reached.");
    }
  }
  // Ends whatever is still going on.
  ~Request() { close(*shared_, handle_); }
  Request(const Request&) = delete;
  Request& operator=(const Request&) = delete;
  operator HINTERNET() const { return handle_; }

  // Starts something and waits until WinHTTP is done with it. False when there is
  // no proxy to go through.
  template <class F> bool run(F&& start, const Patience& patience)
  {
    {
      const std::lock_guard lock(shared_->mutex);
      shared_->done = false;
    }
    if (!start()) {
      const DWORD code = GetLastError();
      if (shared_->stopped)
        return stop();
      fail(code);
    }
    std::unique_lock lock(shared_->mutex);
    while (!shared_->done)
      shared_->changed.wait_for(lock, std::chrono::milliseconds(patience.next()));
    if (shared_->stopped)
      return stop();
    if (shared_->error)
      fail(shared_->error);
    return true;
  }

  char* buffer() { return shared_->buffer; }
  static constexpr DWORD kBuffer = 16 * 1024;
  DWORD read() const { return shared_->read; }

private:
  struct Shared {
    std::mutex mutex;
    std::condition_variable changed;
    bool done = false;
    DWORD error = 0;
    DWORD read = 0;
    char buffer[kBuffer];
    // These are used before the request starts and in its callbacks, which come
    // one after the other.
    std::wstring host;
    Route route = Route::Direct;
    std::atomic<bool> stopped{false}; // by a callback, because of where it leads
    std::atomic<bool> closed{false};
  };

  // Once only: the number may already belong to another request after that.
  static void close(Shared& shared, HINTERNET handle)
  {
    if (!shared.closed.exchange(true))
      WinHttpCloseHandle(handle);
  }

  bool stop() const
  {
    if (shared_->route != Route::Proxy)
      throw std::runtime_error(kLocal);
    return false;
  }

  static void CALLBACK report(HINTERNET handle, DWORD_PTR context, DWORD status, void* information, DWORD length)
  {
    auto* kept = reinterpret_cast<std::shared_ptr<Shared>*>(context);
    if (!kept)
      return;
    const std::shared_ptr<Shared> alive = *kept;
    Shared& shared = *alive;
    const auto finish = [&](DWORD error, DWORD read) {
      const std::lock_guard lock(shared.mutex);
      shared.done = true;
      shared.error = error;
      shared.read = read;
      shared.changed.notify_all();
    };
    const auto stop = [&] {
      shared.stopped = true;
      close(shared, handle);
      finish(0, 0);
    };
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_RESOLVING_NAME:
      // With a proxy it is the proxy's name. The server's own means that there is
      // none, and closing the request now ends it before it connects anywhere.
      if (shared.route == Route::Proxy && CompareStringOrdinal(static_cast<const wchar_t*>(information), -1, shared.host.c_str(), -1, TRUE) == CSTR_EQUAL)
        stop();
      break;
    case WINHTTP_CALLBACK_STATUS_CONNECTING_TO_SERVER:
      // Only for a Windows that looks up the name once more, see direct().
      if (shared.route == Route::Direct && !isPublic(static_cast<const wchar_t*>(information)))
        stop();
      break;
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: finish(0, 0); break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: finish(0, length); break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: finish(static_cast<const WINHTTP_ASYNC_RESULT*>(information)->dwError, 0); break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: delete kept; break;
    default: break;
    }
  }

  HINTERNET handle_;
  std::shared_ptr<Shared> shared_;
};

class WinHttpTransport final : public HttpsTransport {
public:
  // Without `test` it is the one for themes.
  explicit WinHttpTransport(std::optional<LoopbackTransport> test) : test_(std::move(test))
  {
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
      throw std::runtime_error("This PC has no network.");
  }
  ~WinHttpTransport() override { WSACleanup(); }

  HttpsResponse get(const HttpsUrl& url, HttpsLimits limits, const std::atomic<bool>& cancelled, size_t& received) override
  {
    const Patience patience{GetTickCount64() + static_cast<ULONGLONG>(std::max<long long>(limits.time.count(), 0)), cancelled};
    const bool allowLocal = test_ && test_->allowLocal;
    std::vector<std::wstring> addresses;
    if (test_ && test_->addresses)
      std::transform(test_->addresses->begin(), test_->addresses->end(), std::back_inserter(addresses), &platform::widen);
    else
      addresses = addressesOf(platform::widen(url.host), patience);
    if (!allowLocal && !std::all_of(addresses.begin(), addresses.end(), &isPublic))
      throw std::runtime_error(kLocal);

    // A proxy looks up the name itself, and there is no telling where it leads.
    if (auto response = ask(url, limits.bytes, patience, received, Route::Proxy, L""))
      return std::move(*response);

    // One address of each kind, because not every network has both.
    if (addresses.empty())
      throw std::runtime_error("The server cannot be reached (name not found).");
    const auto isSixth = [](const std::wstring& address) { return address.find(L':') != std::wstring::npos; };
    const auto other = std::find_if(addresses.begin(), addresses.end(), [&](const std::wstring& address) { return isSixth(address) != isSixth(addresses.front()); });
    const Route route = allowLocal ? Route::DirectLocal : Route::Direct;
    try {
      return *ask(url, limits.bytes, patience, received, route, addresses.front());
    } catch (const CannotConnect&) {
      if (other == addresses.end() || received > 0)
        throw;
    }
    return *ask(url, limits.bytes, patience, received, route, *other);
  }

private:
  // Nothing when it should go through a proxy and there is none.
  std::optional<HttpsResponse> ask(const HttpsUrl& url, size_t limit, const Patience& patience, size_t& received, Route route, const std::wstring& address) const
  {
    const std::wstring host = platform::widen(url.host);
    const std::wstring proxy = platform::widen(test_ ? test_->proxy : "");
    const DWORD access = route != Route::Proxy || (test_ && proxy.empty()) ? WINHTTP_ACCESS_TYPE_NO_PROXY : test_ ? WINHTTP_ACCESS_TYPE_NAMED_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    const Internet session(WinHttpOpen(L"Shard", access, access == WINHTTP_ACCESS_TYPE_NAMED_PROXY ? proxy.c_str() : WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    // Windows 10 has no TLS 1.3 here and refuses the pair.
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols)))
      setOption(session, WINHTTP_OPTION_SECURE_PROTOCOLS, WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2);

    const Internet connection(WinHttpConnect(session, host.c_str(), test_ ? test_->port : static_cast<INTERNET_PORT>(INTERNET_DEFAULT_HTTPS_PORT), 0));
    Request request(WinHttpOpenRequest(connection, L"GET", platform::widen(url.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       (test_ ? 0 : WINHTTP_FLAG_SECURE) | WINHTTP_FLAG_ESCAPE_DISABLE),
                    host, route);
    setOption(request, WINHTTP_OPTION_DISABLE_FEATURE, WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION);
    // Never offers the user's Windows account to a server.
    setOption(request, WINHTTP_OPTION_AUTOLOGON_POLICY, WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH);
    setOption(request, WINHTTP_OPTION_REDIRECT_POLICY, WINHTTP_OPTION_REDIRECT_POLICY_NEVER);
    if (route != Route::Proxy) {
      setOption(request, WINHTTP_OPTION_CONNECT_TIMEOUT, kConnectMs);
      // Connects to the address that was checked, whatever the name says by now.
      // The certificate is still that of the name. Windows before 10 21H1 does
      // not know this option; the callback above looks at the address there.
      WinHttpSetOption(request, WINHTTP_OPTION_RESOLUTION_HOSTNAME, const_cast<wchar_t*>(address.c_str()), static_cast<DWORD>((address.size() + 1) * sizeof(wchar_t)));
    }

    if (!request.run([&] { return WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0); }, patience))
      return std::nullopt;
    request.run([&] { return WinHttpReceiveResponse(request, nullptr); }, patience);

    HttpsResponse response;
    DWORD status = 0, size = sizeof(status);
    require(WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX));
    response.status = static_cast<int>(status);
    if (status != HTTP_STATUS_OK) {
      response.location = header(request, WINHTTP_QUERY_LOCATION);
      return response;
    }
    for (;;) {
      request.run([&] { return WinHttpReadData(request, request.buffer(), Request::kBuffer, nullptr); }, patience);
      if (request.read() == 0)
        return response;
      received += request.read();
      if (response.body.size() + request.read() > limit)
        throw std::runtime_error("The file is too large.");
      response.body.append(request.buffer(), request.read());
    }
  }

  static std::string header(HINTERNET request, DWORD which)
  {
    wchar_t text[2100];
    DWORD size = sizeof(text);
    if (!WinHttpQueryHeaders(request, which, WINHTTP_HEADER_NAME_BY_INDEX, text, &size, WINHTTP_NO_HEADER_INDEX))
      return {};
    return platform::narrow(std::wstring(text, size / sizeof(wchar_t)));
  }

  std::optional<LoopbackTransport> test_;
};

} // namespace

std::unique_ptr<HttpsTransport> createHttpsTransport() { return std::make_unique<WinHttpTransport>(std::nullopt); }
std::unique_ptr<HttpsTransport> createLoopbackTransport(LoopbackTransport settings) { return std::make_unique<WinHttpTransport>(std::move(settings)); }

} // namespace shard::ui::themes

#include "http_client.h"

#include "text.h"

#include <windows.h>
#include <winhttp.h>

#include <array>
#include <fstream>

namespace shard::update {

namespace {

struct Handle {
  HINTERNET value = nullptr;
  explicit Handle(HINTERNET handle) : value(handle) {}
  ~Handle()
  {
    if (value)
      WinHttpCloseHandle(value);
  }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
};

[[noreturn]] void failed(const char* step)
{
  throw HttpError(std::string(step) + " failed (WinHTTP error " + std::to_string(GetLastError()) + ")");
}

} // namespace

HttpClient::HttpClient(const std::string& userAgent, HttpTimeouts timeouts)
{
  session_ = WinHttpOpen(wide(userAgent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                         WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session_)
    failed("Opening an HTTP session");
  WinHttpSetTimeouts(session_, timeouts.connectMs, timeouts.connectMs, timeouts.receiveMs, timeouts.receiveMs);
  // Without this, sending fails on systems whose default still is TLS 1.0.
  DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
  if (!WinHttpSetOption(session_, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols)) {
    protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    WinHttpSetOption(session_, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof protocols);
  }
}

HttpClient::~HttpClient()
{
  if (session_)
    WinHttpCloseHandle(session_);
}

void HttpClient::cancel()
{
  std::lock_guard lock(mutex_);
  cancelled_ = true;
  // Closing the request is WinHTTP's way to end a blocked synchronous call.
  if (active_)
    WinHttpCloseHandle(active_);
  active_ = nullptr;
}

void HttpClient::request(const std::string& url, uint64_t maxBytes, const std::function<void(const char*, size_t)>& data)
{
  const std::wstring address = wide(url);
  URL_COMPONENTS parts{};
  parts.dwStructSize = sizeof parts;
  parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parts))
    failed("Reading the address");
  const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
  const std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength + parts.dwExtraInfoLength);

  const Handle connection(WinHttpConnect(session_, host.c_str(), parts.nPort, 0));
  if (!connection.value)
    failed("Connecting");
  // Redirects are followed, and WinHTTP refuses one from https to http.
  HINTERNET handle = WinHttpOpenRequest(connection.value, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES,
                                        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
  if (!handle)
    failed("Opening the request");
  {
    std::lock_guard lock(mutex_);
    if (cancelled_) {
      WinHttpCloseHandle(handle);
      throw HttpError("Cancelled");
    }
    active_ = handle;
  }
  struct Release {
    HttpClient& client;
    ~Release()
    {
      std::lock_guard lock(client.mutex_);
      if (client.active_)
        WinHttpCloseHandle(client.active_);
      client.active_ = nullptr;
    }
  } release{*this};

  if (!WinHttpSendRequest(handle, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(handle, nullptr))
    failed("Sending the request");
  DWORD status = 0, size = sizeof status;
  if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                           &status, &size, WINHTTP_NO_HEADER_INDEX))
    failed("Reading the answer");
  if (status != 200)
    throw HttpError("The server answered with status " + std::to_string(status), static_cast<int>(status));

  uint64_t total = 0;
  std::array<char, 64 * 1024> buffer;
  for (;;) {
    DWORD read = 0;
    if (!WinHttpReadData(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read))
      failed("Receiving data");
    if (read == 0)
      return;
    total += read;
    if (total > maxBytes)
      throw HttpError("The answer is larger than expected");
    data(buffer.data(), read);
  }
}

std::string HttpClient::get(const std::string& url, size_t maxBytes)
{
  std::string body;
  request(url, maxBytes, [&](const char* data, size_t size) { body.append(data, size); });
  return body;
}

void HttpClient::download(const std::string& url, const std::filesystem::path& to, uint64_t size,
                          const std::function<void(uint64_t)>& received)
{
  std::ofstream out(to, std::ios::binary | std::ios::trunc);
  uint64_t total = 0;
  try {
    if (!out)
      throw HttpError("Could not create the download file");
    request(url, size, [&](const char* data, size_t count) {
      out.write(data, static_cast<std::streamsize>(count));
      if (!out)
        throw HttpError("Could not write the download file; the disk may be full");
      total += count;
      if (received)
        received(total);
    });
    out.close();
    if (!out)
      throw HttpError("Could not write the download file; the disk may be full");
    if (total != size)
      throw HttpError("The download ended early: " + std::to_string(total) + " of " + std::to_string(size) + " bytes");
  } catch (...) {
    out.close();
    std::error_code error;
    std::filesystem::remove(to, error);
    throw;
  }
}

} // namespace shard::update

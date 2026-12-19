#include "themes/remote/remote_files.h"

#include "services/text.h"
#include "themes/file_kind.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>
#include <vector>

namespace shard::ui::themes {

namespace fs = std::filesystem;

namespace {

constexpr int kMaxRedirects = 5;
constexpr auto kTimeout = std::chrono::seconds(8); // for each request
constexpr int64_t kFreshMs = 7LL * 24 * 60 * 60 * 1000;
constexpr uintmax_t kMaxFolder = 64 * 1024 * 1024;
constexpr std::string_view kHeader = "shard-remote-1";

constexpr const char* kTooMuch = "The theme uses too much from the web.";

size_t sizeLimit(RemoteKind kind) { return kind == RemoteKind::Sheet ? 2 * 1024 * 1024 : 10 * 1024 * 1024; }

bool isAlphanumeric(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }

bool isPublicHost(const std::string& host)
{
  if (host.empty() || host.size() > 253)
    return false;
  std::string last;
  int labels = 0;
  for (size_t at = 0; at <= host.size(); ++labels) {
    const size_t dot = std::min(host.find('.', at), host.size());
    last = host.substr(at, dot - at);
    if (last.empty() || last.size() > 63 || !isAlphanumeric(last.front()) || !isAlphanumeric(last.back()))
      return false;
    if (!std::all_of(last.begin(), last.end(), [](char c) { return isAlphanumeric(c) || c == '-'; }))
      return false;
    at = dot + 1;
  }
  // "127.0.0.1", "0x7f.1" and the like end in a number; names never do.
  if (labels < 2 || (last[0] >= '0' && last[0] <= '9'))
    return false;
  // Names that only mean something in a local network, or nothing at all. Other
  // names can lead there too, which the transport looks after.
  for (const char* local : {"localhost", "localdomain", "local", "internal", "lan", "home", "intranet", "corp", "private", "arpa", "test", "invalid", "onion"})
    if (last == local)
      return false;
  return true;
}

// The address a redirect leads to. Only a complete one or a path on the same
// host; nothing real needs more.
std::optional<HttpsUrl> follow(const HttpsUrl& from, const std::string& location)
{
  if (location.starts_with('/') && !location.starts_with("//"))
    return parseHttpsUrl("https://" + from.host + location);
  return parseHttpsUrl(location);
}

// An error page is no style sheet, and a web page is no picture.
void checkContent(const std::string& body, RemoteKind kind)
{
  const FileKind found = fileKind(body);
  if (kind == RemoteKind::Sheet ? found != FileKind::Text : found == FileKind::Text || found == FileKind::Unknown)
    throw std::runtime_error(kind == RemoteKind::Sheet ? "The address does not lead to a style sheet." : "The address does not lead to a picture or a font.");
}

} // namespace

std::optional<HttpsUrl> parseHttpsUrl(std::string_view text)
{
  if (text.size() > 2048)
    return std::nullopt;
  constexpr std::string_view kScheme = "https://";
  if (services::lowerText(text.substr(0, kScheme.size())) != kScheme)
    return std::nullopt;
  text.remove_prefix(kScheme.size());
  text = text.substr(0, text.find('#'));

  const size_t end = std::min(text.find_first_of("/?"), text.size());
  std::string host(text.substr(0, end));
  for (char& c : host)
    c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  if (host.ends_with(":443"))
    host.resize(host.size() - 4);
  // Also refuses "user@host", "host:8080" and "[::1]".
  if (!isPublicHost(host))
    return std::nullopt;

  HttpsUrl url{host, "/"};
  std::string_view rest = text.substr(end);
  if (rest.starts_with('/'))
    rest.remove_prefix(1);
  for (const char c : rest) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte < 0x20 || byte == 0x7F || c == '\\')
      return std::nullopt;
    if (byte >= 0x80 || std::string_view(" \"<>^`{|}").find(c) != std::string_view::npos) {
      char encoded[4];
      std::snprintf(encoded, sizeof(encoded), "%%%02X", byte);
      url.path += encoded;
    } else {
      url.path += c;
    }
  }
  return url;
}

RemoteFiles::RemoteFiles(fs::path folder, std::unique_ptr<HttpsTransport> transport, std::function<int64_t()> clock)
    : folder_(std::move(folder)), transport_(std::move(transport)), clock_(std::move(clock))
{
}

std::optional<std::string> RemoteFiles::cached(const std::string& url, RemoteKind kind) const
{
  auto copy = load(url, kind);
  return copy ? std::optional(std::move(copy->body)) : std::nullopt;
}

std::string RemoteFiles::fetch(const std::string& url, RemoteKind kind, RemoteBudget& budget, const std::atomic<bool>& cancelled)
{
  auto old = load(url, kind);
  const auto use = [&] {
    if (old->body.size() > budget.bytes)
      throw std::runtime_error(kTooMuch);
    budget.bytes -= old->body.size();
    return std::move(old->body);
  };
  const int64_t age = old ? clock_() - old->savedMs : -1;
  if (age >= 0 && age < kFreshMs)
    return use();
  std::string body;
  try {
    body = download(url, kind, budget, cancelled);
  } catch (const std::runtime_error&) {
    if (!old)
      throw;
    return use();
  }
  std::error_code ec;
  fs::create_directories(folder_, ec);
  // Themes read the copy. A virus scanner can hold a new file for a moment.
  const std::string text = std::string(kHeader) + "\n" + url + "\n" + std::to_string(clock_()) + "\n" + body;
  std::string error;
  for (int tries = 1; !services::writeFileAtomic(services::fromPath(file(url)), text, error); ++tries) {
    if (tries == 4 || cancelled.load(std::memory_order_relaxed))
      throw std::runtime_error("The file could not be saved.");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  return body;
}

std::string RemoteFiles::download(const std::string& address, RemoteKind kind, RemoteBudget& budget, const std::atomic<bool>& cancelled) const
{
  using std::chrono::steady_clock;
  auto url = parseHttpsUrl(address);
  for (int redirects = 0; url; ++redirects) {
    if (budget.bytes == 0 || budget.time.count() <= 0)
      throw std::runtime_error(kTooMuch);
    const HttpsLimits limits{std::min(sizeLimit(kind), budget.bytes), std::min<std::chrono::milliseconds>(kTimeout, budget.time)};
    size_t received = 0;
    const auto start = steady_clock::now();
    const auto pay = [&] {
      budget.bytes -= std::min(budget.bytes, received);
      budget.time -= std::chrono::ceil<std::chrono::milliseconds>(steady_clock::now() - start);
    };
    HttpsResponse response;
    try {
      response = transport_->get(*url, limits, cancelled, received);
    } catch (const std::runtime_error&) {
      pay();
      if (budget.bytes == 0 || budget.time.count() <= 0)
        throw std::runtime_error(kTooMuch);
      throw;
    }
    pay();
    if (response.status == 200) {
      if (response.body.size() > sizeLimit(kind))
        throw std::runtime_error("The file is too large.");
      checkContent(response.body, kind);
      return std::move(response.body);
    }
    if (response.status < 301 || response.status > 308 || response.location.empty())
      throw std::runtime_error("The server answered with an error (" + std::to_string(response.status) + ").");
    if (redirects == kMaxRedirects)
      throw std::runtime_error("The server redirects too often.");
    url = follow(*url, response.location);
    if (!url)
      throw std::runtime_error("The server redirects to an address that is not allowed.");
  }
  throw std::runtime_error("Only https addresses of public servers can be used.");
}

fs::path RemoteFiles::file(const std::string& url) const
{
  // FNV-1a. Two addresses with the same name are told apart by the header.
  uint64_t hash = 0xcbf29ce484222325;
  for (const char c : url)
    hash = (hash ^ static_cast<unsigned char>(c)) * 0x100000001b3;
  char name[32];
  std::snprintf(name, sizeof(name), "%016llx.bin", static_cast<unsigned long long>(hash));
  return folder_ / name;
}

std::optional<RemoteFiles::Copy> RemoteFiles::load(const std::string& url, RemoteKind kind) const
{
  auto text = services::readTextFile(services::fromPath(file(url)), sizeLimit(kind) + 4096);
  if (!text)
    return std::nullopt;
  const std::string start = std::string(kHeader) + "\n" + url + "\n";
  const size_t end = text->find('\n', std::min(start.size(), text->size()));
  if (!text->starts_with(start) || end == std::string::npos)
    return std::nullopt;
  // Says when it was last used, for trim(). Once a day is enough.
  std::error_code ec;
  const auto now = fs::file_time_type::clock::now();
  if (now - fs::last_write_time(file(url), ec) > std::chrono::hours(24) && !ec)
    fs::last_write_time(file(url), now, ec);
  Copy copy;
  copy.savedMs = std::strtoll(text->c_str() + start.size(), nullptr, 10);
  copy.body = text->substr(end + 1);
  try {
    checkContent(copy.body, kind);
  } catch (const std::runtime_error&) {
    return std::nullopt;
  }
  return copy;
}

void RemoteFiles::trim() const
{
  struct Entry {
    fs::path path;
    uintmax_t size;
    fs::file_time_type time;
  };
  std::vector<Entry> entries;
  uintmax_t total = 0;
  std::error_code ec;
  for (fs::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code ignored;
    if (!it->is_regular_file(ignored))
      continue;
    const auto time = it->last_write_time(ignored);
    // Left behind by an app that ended while it was writing.
    if (it->path().extension() == ".tmp" && fs::file_time_type::clock::now() - time > std::chrono::hours(1))
      fs::remove(it->path(), ignored);
    if (it->path().extension() != ".bin")
      continue;
    entries.push_back({it->path(), it->file_size(ignored), time});
    total += entries.back().size;
  }
  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
  for (const Entry& entry : entries) {
    if (total <= kMaxFolder)
      break;
    if (fs::remove(entry.path, ec))
      total -= entry.size;
  }
}

} // namespace shard::ui::themes

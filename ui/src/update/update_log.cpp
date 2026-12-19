#include "update_log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

constexpr uintmax_t kMaxFile = 2 * 1024 * 1024;
constexpr size_t kMaxMessage = 8000;

std::string isoTime(std::chrono::system_clock::time_point time)
{
  using namespace std::chrono;
  const auto ms = duration_cast<milliseconds>(time.time_since_epoch()).count();
  const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
  std::tm utc{};
#ifdef _WIN32
  gmtime_s(&utc, &seconds);
#else
  gmtime_r(&seconds, &utc);
#endif
  char text[40];
  std::snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
                utc.tm_hour, utc.tm_min, utc.tm_sec, static_cast<int>(ms % 1000));
  return text;
}

} // namespace

std::string withoutUrlSecrets(const std::string& text)
{
  std::string result;
  size_t at = 0;
  while (at < text.size()) {
    const size_t http = std::min(text.find("http://", at), text.find("https://", at));
    if (http == std::string::npos)
      break;
    const size_t end = std::min(text.find_first_of(" \t\r\n\"<>", http), text.size());
    std::string url = text.substr(http, end - http);
    url.resize(std::min(url.find_first_of("?#"), url.size()));
    // user:password@host
    const size_t host = url.find("//") + 2, path = std::min(url.find('/', host), url.size());
    if (const size_t user = url.rfind('@', path); user != std::string::npos && user >= host)
      url.erase(host, user + 1 - host);
    result.append(text, at, http - at).append(url);
    at = end;
  }
  return result.append(text, at, std::string::npos);
}

UpdateLog::UpdateLog(fs::path directory, std::function<void(const contract::DevConsoleLine&)> feed)
    : directory_(std::move(directory)), feed_(std::move(feed))
{
}

void UpdateLog::write(const char* severity, const std::string& message)
{
  const auto now = std::chrono::system_clock::now();
  contract::DevConsoleLine line;
  line.t = static_cast<decltype(line.t)>(
      std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
  line.level = "updates";
  line.text = std::string("[") + severity + "] " + withoutUrlSecrets(message).substr(0, kMaxMessage);
  if (feed_)
    feed_(line);

  std::lock_guard lock(mutex_);
  std::error_code error;
  fs::create_directories(directory_, error);
  const fs::path file = directory_ / "updates.log";
  if (const uintmax_t size = fs::file_size(file, error); !error && size > kMaxFile) {
    fs::path old = file;
    old += ".1";
    fs::rename(file, old, error);
  }
  std::ofstream out(file, std::ios::binary | std::ios::app);
  out << isoTime(now) << ' ' << line.text << '\n';
}

} // namespace shard::update

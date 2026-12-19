#include "services/text.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <system_error>

namespace shard::ui::services {

namespace fs = std::filesystem;

fs::path toPath(std::string_view utf8)
{
  return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string fromPath(const fs::path& path)
{
  const std::u8string text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

std::string joinPath(const std::string& directory, std::string_view name)
{
  return fromPath(toPath(directory) / toPath(name));
}

std::string fileName(const std::string& path)
{
  const size_t slash = path.find_last_of("/\\");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string extension(const std::string& path)
{
  const std::string name = fileName(path);
  const size_t dot = name.rfind('.');
  return dot == std::string::npos || dot == 0 ? std::string() : lowerText(std::string_view(name).substr(dot + 1));
}

char32_t nextCodePoint(std::string_view text, size_t& index)
{
  const auto byte = [&](size_t i) { return static_cast<unsigned char>(text[i]); };
  const unsigned char lead = byte(index);
  if (lead < 0x80) {
    ++index;
    return lead;
  }
  const int length = (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xe ? 3 : (lead >> 3) == 0x1e ? 4 : 0;
  if (!length || index + static_cast<size_t>(length) > text.size()) {
    ++index;
    return 0xfffd;
  }
  char32_t point = length == 2 ? lead & 0x1f : length == 3 ? lead & 0x0f : lead & 0x07;
  for (int i = 1; i < length; ++i) {
    const unsigned char next = byte(index + static_cast<size_t>(i));
    if ((next & 0xc0) != 0x80) {
      ++index;
      return 0xfffd;
    }
    point = (point << 6) | (next & 0x3f);
  }
  const bool overlong = point < (length == 2 ? 0x80u : length == 3 ? 0x800u : 0x10000u);
  if (overlong || point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff)) {
    ++index;
    return 0xfffd;
  }
  index += static_cast<size_t>(length);
  return point;
}

void appendCodePoint(std::string& out, char32_t point)
{
  if (point < 0x80) {
    out += static_cast<char>(point);
  } else if (point < 0x800) {
    out += static_cast<char>(0xc0 | (point >> 6));
    out += static_cast<char>(0x80 | (point & 0x3f));
  } else if (point < 0x10000) {
    out += static_cast<char>(0xe0 | (point >> 12));
    out += static_cast<char>(0x80 | ((point >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (point & 0x3f));
  } else {
    out += static_cast<char>(0xf0 | (point >> 18));
    out += static_cast<char>(0x80 | ((point >> 12) & 0x3f));
    out += static_cast<char>(0x80 | ((point >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (point & 0x3f));
  }
}

std::string sanitizeUtf8(std::string_view text)
{
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();)
    appendCodePoint(out, nextCodePoint(text, i));
  return out;
}

static char32_t lowerCodePoint(char32_t c)
{
  if (c >= 'A' && c <= 'Z')
    return c + 32;
  if (c < 0xc0)
    return c;
  if (c <= 0xde)
    return c == 0xd7 ? c : c + 32;
  // Latin Extended-A/B pairs: upper case is even, or odd inside two runs.
  if ((c >= 0x100 && c <= 0x137 && c != 0x130) || (c >= 0x14a && c <= 0x177) || (c >= 0x1e00 && c <= 0x1e95) ||
      (c >= 0x1ea0 && c <= 0x1eff) || (c >= 0x460 && c <= 0x481) || (c >= 0x48a && c <= 0x4bf) ||
      (c >= 0x4d0 && c <= 0x52f))
    return c | 1;
  if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17e))
    return c & 1 ? c + 1 : c;
  if (c == 0x178)
    return 0xff;
  if (c >= 0x391 && c <= 0x3a9)
    return c + 32;
  if (c >= 0x410 && c <= 0x42f)
    return c + 32;
  if (c >= 0x400 && c <= 0x40f)
    return c + 80;
  return c;
}

std::string lowerText(std::string_view text)
{
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size();)
    appendCodePoint(out, lowerCodePoint(nextCodePoint(text, i)));
  return out;
}

std::string trimText(std::string_view text)
{
  const auto space = [](char c) { return static_cast<unsigned char>(c) <= 0x20; };
  while (!text.empty() && space(text.front()))
    text.remove_prefix(1);
  while (!text.empty() && space(text.back()))
    text.remove_suffix(1);
  return std::string(text);
}

std::string withThousands(int64_t value)
{
  std::string digits = std::to_string(value < 0 ? -value : value);
  for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3)
    digits.insert(static_cast<size_t>(i), ",");
  return value < 0 ? "-" + digits : digits;
}

std::optional<std::string> readTextFile(const std::string& path, uintmax_t maxBytes)
{
  std::error_code ec;
  const uintmax_t size = fs::file_size(toPath(path), ec);
  if (ec || size > maxBytes)
    return std::nullopt;
  std::ifstream in(toPath(path), std::ios::binary);
  if (!in)
    return std::nullopt;
  std::string content(static_cast<size_t>(size), '\0');
  in.read(content.data(), static_cast<std::streamsize>(content.size()));
  content.resize(static_cast<size_t>(in.gcount()));
  return content;
}

bool writeFileAtomic(const std::string& path, std::string_view content, std::string& error)
{
  static std::atomic<uint32_t> serial{0};
  const fs::path target = toPath(path);
  fs::path temporary = target;
  temporary += "." + std::to_string(nowMs()) + "-" + std::to_string(++serial) + ".tmp";
  std::error_code ec;
  fs::create_directories(target.parent_path(), ec);
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    out.flush();
    if (!out) {
      error = "Could not write " + path;
      out.close();
      fs::remove(temporary, ec);
      return false;
    }
  }
  fs::rename(temporary, target, ec);
  if (ec) {
    error = "Could not replace " + path + ": " + ec.message();
    std::error_code ignored;
    fs::remove(temporary, ignored);
    return false;
  }
  return true;
}

int64_t nowMs()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string isoTimestamp(int64_t epochMs)
{
  const std::time_t seconds = static_cast<std::time_t>(epochMs >= 0 ? epochMs / 1000 : (epochMs - 999) / 1000);
  const int ms = static_cast<int>(epochMs - static_cast<int64_t>(seconds) * 1000);
  std::tm utc{};
#ifdef _WIN32
  gmtime_s(&utc, &seconds);
#else
  gmtime_r(&seconds, &utc);
#endif
  char text[40];
  std::snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", utc.tm_year + 1900, utc.tm_mon + 1,
                utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec, ms);
  return text;
}

std::string fileTimestamp(int64_t epochMs)
{
  std::string text = isoTimestamp(epochMs);
  for (char& c : text)
    if (c == ':' || c == '.')
      c = '-';
  return text;
}

} // namespace shard::ui::services

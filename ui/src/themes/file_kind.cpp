#include "themes/file_kind.h"

#include <algorithm>
#include <string>

namespace shard::ui::themes {

namespace {

std::string lowerAscii(std::string_view text)
{
  std::string out(text);
  for (char& c : out)
    c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return out;
}

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

} // namespace

FileKind fileKind(std::string_view bytes)
{
  const auto starts = [&](std::string_view magic) { return bytes.starts_with(magic); };
  if (starts("\x89PNG\r\n\x1A\n"))
    return FileKind::Png;
  if (starts("\xFF\xD8\xFF"))
    return FileKind::Jpeg;
  if (starts("GIF87a") || starts("GIF89a"))
    return FileKind::Gif;
  if (starts("RIFF") && bytes.substr(0, 12).ends_with("WEBP") && bytes.size() >= 12)
    return FileKind::WebP;
  if (starts("wOFF"))
    return FileKind::Woff;
  if (starts("wOF2"))
    return FileKind::Woff2;
  if (starts("OTTO") || starts("true") || starts("ttcf") || starts(std::string_view("\0\1\0\0", 4)))
    return FileKind::OpenType;
  if (bytes.empty() || bytes.substr(0, 4096).find('\0') != std::string_view::npos)
    return FileKind::Unknown;

  std::string_view text = bytes;
  if (text.starts_with("\xEF\xBB\xBF"))
    text.remove_prefix(3);
  while (!text.empty() && isSpace(text.front()))
    text.remove_prefix(1);
  if (!text.starts_with('<'))
    return FileKind::Text;
  const std::string head = lowerAscii(text.substr(0, 4096));
  return head.find("<svg") != std::string::npos && head.find("<html") == std::string::npos ? FileKind::Svg : FileKind::Unknown;
}

bool isPicture(FileKind kind)
{
  return kind == FileKind::Png || kind == FileKind::Jpeg || kind == FileKind::Gif || kind == FileKind::WebP || kind == FileKind::Svg;
}

bool isFont(FileKind kind) { return kind == FileKind::Woff || kind == FileKind::Woff2 || kind == FileKind::OpenType; }

uint64_t pixelCount(std::string_view bytes)
{
  const auto byte = [&](size_t at) { return at < bytes.size() ? static_cast<uint64_t>(static_cast<unsigned char>(bytes[at])) : 0; };
  const auto big = [&](size_t at, int count) {
    uint64_t value = 0;
    for (int i = 0; i < count; ++i)
      value = value << 8 | byte(at + static_cast<size_t>(i));
    return value;
  };
  const auto little = [&](size_t at, int count) {
    uint64_t value = 0;
    for (int i = count; i-- > 0;)
      value = value << 8 | byte(at + static_cast<size_t>(i));
    return value;
  };

  uint64_t most = 0;
  switch (fileKind(bytes)) {
  case FileKind::Png: return big(16, 4) * big(20, 4);
  case FileKind::Gif: return little(6, 2) * little(8, 2);
  case FileKind::Jpeg:
    for (size_t at = 2; at + 1 < bytes.size();) {
      // The picture itself follows a segment without a length. In it, 0xFF is
      // followed by 0 or by a restart marker.
      const uint64_t marker = byte(at) == 0xFF ? byte(at + 1) : 0;
      if (marker == 0 || marker == 0xFF || (marker >= 0xD0 && marker <= 0xD8)) {
        ++at;
        continue;
      }
      if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC)
        most = std::max(most, big(at + 5, 2) * big(at + 7, 2));
      at += 2 + static_cast<size_t>(big(at + 2, 2));
    }
    return most;
  case FileKind::WebP:
    for (size_t at = 12; at + 8 <= bytes.size();) {
      const std::string_view chunk = bytes.substr(at, 4);
      const size_t data = at + 8;
      if (chunk == "VP8X")
        most = std::max(most, (little(data + 4, 3) + 1) * (little(data + 7, 3) + 1));
      else if (chunk == "VP8 ")
        most = std::max(most, (little(data + 6, 2) & 0x3FFF) * (little(data + 8, 2) & 0x3FFF));
      else if (chunk == "VP8L")
        most = std::max(most, ((little(data + 1, 4) & 0x3FFF) + 1) * ((little(data + 1, 4) >> 14 & 0x3FFF) + 1));
      const size_t size = static_cast<size_t>(little(at + 4, 4));
      at = data + size + size % 2;
    }
    return most;
  default: return 0;
  }
}

namespace {
constexpr std::string_view kBase64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
}

std::string decodeBase64(std::string_view text)
{
  std::string out;
  unsigned bits = 0;
  int count = 0;
  for (const char c : text) {
    const size_t value = kBase64.find(c);
    if (value == std::string_view::npos)
      continue;
    bits = bits << 6 | static_cast<unsigned>(value);
    if ((count += 6) >= 8) {
      count -= 8;
      out += static_cast<char>(bits >> count & 0xFF);
    }
  }
  return out;
}

std::string encodeBase64(std::string_view bytes)
{
  std::string out;
  for (size_t i = 0; i < bytes.size(); i += 3) {
    unsigned bits = 0;
    for (size_t k = 0; k < 3; ++k)
      bits = bits << 8 | (i + k < bytes.size() ? static_cast<unsigned char>(bytes[i + k]) : 0u);
    for (size_t k = 0; k < 4; ++k)
      out += i + k <= bytes.size() ? kBase64[bits >> (18 - 6 * k) & 63] : '=';
  }
  return out;
}

} // namespace shard::ui::themes

// What a file is, by its first bytes. Names and what a server says do not count.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace shard::ui::themes {

enum class FileKind { Unknown, Text, Png, Jpeg, Gif, WebP, Svg, Woff, Woff2, OpenType };

FileKind fileKind(std::string_view bytes);
bool isPicture(FileKind kind);
bool isFont(FileKind kind);

// The most one picture of a theme may have, and so 64 MB when it is shown. A few
// bytes of a file can ask for much more.
inline constexpr uint64_t kMaxPixels = 16 * 1000 * 1000;

// Width times height as the file itself states it, without decoding the picture.
// Where it says so more than once, the largest. 0 when it does not say.
uint64_t pixelCount(std::string_view picture);

// Leaves out what does not belong there, like line breaks.
std::string decodeBase64(std::string_view text);
std::string encodeBase64(std::string_view bytes);

} // namespace shard::ui::themes

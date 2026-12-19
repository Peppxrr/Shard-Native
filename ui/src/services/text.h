// UTF-8 text and path helpers for the service layer. Every string that crosses
// a service boundary is UTF-8; these convert at the filesystem edge, so
// non-ASCII user names and game titles work whatever the Windows code page is.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace shard::ui::services {

std::filesystem::path toPath(std::string_view utf8);
std::string fromPath(const std::filesystem::path& path);
std::string joinPath(const std::string& directory, std::string_view name);
std::string fileName(const std::string& path);  // last component, accepts both separators
std::string extension(const std::string& path); // lower case, without the dot

// Lower case for searching and comparing names: ASCII, Latin, Greek and
// Cyrillic. Other scripts pass through unchanged.
std::string lowerText(std::string_view utf8);
std::string trimText(std::string_view text);
std::string withThousands(int64_t value); // 12345 -> "12,345"

// Decodes one code point at `index` and advances it. Malformed bytes give
// U+FFFD, one byte at a time.
char32_t nextCodePoint(std::string_view utf8, size_t& index);
void appendCodePoint(std::string& out, char32_t point);
// Replaces malformed sequences, so text from other programs can go into JSON.
std::string sanitizeUtf8(std::string_view text);

// Whole file as bytes; nullopt when it cannot be read or is larger than `maxBytes`.
std::optional<std::string> readTextFile(const std::string& path, uintmax_t maxBytes = UINTMAX_MAX);
// Writes next to the target and renames, so readers never see half a file.
bool writeFileAtomic(const std::string& path, std::string_view content, std::string& error);

int64_t nowMs(); // epoch milliseconds
// "2026-12-16T14:05:09.123Z"
std::string isoTimestamp(int64_t epochMs);
// The same with characters file names cannot contain replaced by "-".
std::string fileTimestamp(int64_t epochMs);

} // namespace shard::ui::services

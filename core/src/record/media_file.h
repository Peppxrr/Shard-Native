// Files written by the muxer: UTF-8 paths, unique names and an unbuffered byte
// sink whose data reaches the OS on every write, so a killed core loses only
// what the muxer had not handed over yet.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace shard {

class MediaFile {
public:
  virtual ~MediaFile() = default;
  virtual bool write(const uint8_t* data, size_t size) = 0;
  virtual bool seek(uint64_t position) = 0;
  // False when anything written so far may be missing.
  virtual bool close() = 0;
};

using MediaFileFactory = std::function<std::unique_ptr<MediaFile>(const std::string& path, std::string& error)>;

// Creates or truncates `path`.
std::unique_ptr<MediaFile> createMediaFile(const std::string& path, std::string& error);
// Tests replace the sink to act as a slow or full disk; an empty function
// restores the real one. Not for concurrent use with open writers.
void setMediaFileFactory(MediaFileFactory factory);

// Paths are UTF-8 strings throughout the core; std::filesystem would read a
// narrow string in the process code page on Windows.
std::filesystem::path pathFromUtf8(const std::string& path);
std::string pathToUtf8(const std::filesystem::path& path);

// Creates `dir` if needed and returns an unused
// <dir>/<prefix>-YYYYMMDD-HHMMSS-<microseconds>.mp4 (local time), or an empty
// string with `error` set.
std::string newCapturePath(const std::string& dir, const char* prefix, std::string& error);

void removeFile(const std::string& path);

// After a failed write a fragmented MP4 may end inside a fragment. Cuts it
// back to the last complete one. False when it holds no complete fragment.
bool trimToLastFragment(const std::string& path);

} // namespace shard

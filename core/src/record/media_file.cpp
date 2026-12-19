#include "record/media_file.h"

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <system_error>

namespace shard {

namespace fs = std::filesystem;

namespace {

class StreamFile final : public MediaFile {
public:
  bool open(const std::string& path, std::string& error)
  {
    // The muxer already writes large blocks; a second buffer would only hold
    // data back from the OS. libstdc++ accepts this before the file is open,
    // MSVC only afterwards.
    stream_.rdbuf()->pubsetbuf(nullptr, 0);
    errno = 0;
    stream_.open(pathFromUtf8(path), std::ios::binary | std::ios::trunc);
    if (stream_.is_open()) {
#ifdef _MSC_VER
      stream_.rdbuf()->pubsetbuf(nullptr, 0);
#endif
      return true;
    }
    error = "could not create the file";
    if (errno)
      error += ": " + std::generic_category().message(errno);
    return false;
  }
  bool write(const uint8_t* data, size_t size) override
  {
    stream_.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
    return stream_.good();
  }
  bool seek(uint64_t position) override
  {
    stream_.seekp(static_cast<std::streamoff>(position));
    return stream_.good();
  }
  bool close() override
  {
    stream_.close();
    return stream_.good();
  }

private:
  std::ofstream stream_;
};

std::mutex factoryMutex;
MediaFileFactory factoryOverride;

} // namespace

std::unique_ptr<MediaFile> createMediaFile(const std::string& path, std::string& error)
{
  MediaFileFactory factory;
  {
    std::lock_guard<std::mutex> lock(factoryMutex);
    factory = factoryOverride;
  }
  if (factory)
    return factory(path, error);
  auto file = std::make_unique<StreamFile>();
  if (!file->open(path, error))
    return nullptr;
  return file;
}

void setMediaFileFactory(MediaFileFactory factory)
{
  std::lock_guard<std::mutex> lock(factoryMutex);
  factoryOverride = std::move(factory);
}

fs::path pathFromUtf8(const std::string& path)
{
  return fs::path(std::u8string(path.begin(), path.end()));
}

std::string pathToUtf8(const fs::path& path)
{
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

std::string newCapturePath(const std::string& dir, const char* prefix, std::string& error)
{
  using namespace std::chrono;
  const fs::path folder = pathFromUtf8(dir);
  std::error_code ec;
  fs::create_directories(folder, ec);
  std::error_code ignored;
  if (!fs::is_directory(folder, ignored)) {
    error = "could not create the folder " + dir + (ec ? ": " + ec.message() : std::string());
    return {};
  }
  // Two files of the same microsecond only happen when the clock was set back;
  // step forward until the name is free.
  auto now = system_clock::now();
  for (int attempt = 0; attempt < 1000; ++attempt, now += microseconds(1)) {
    const std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    const auto us = duration_cast<microseconds>(now.time_since_epoch()).count() % 1000000;
    char name[128];
    std::snprintf(name, sizeof(name), "%s-%04d%02d%02d-%02d%02d%02d-%06lld.mp4", prefix, tm.tm_year + 1900,
                  tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, static_cast<long long>(us));
    const fs::path path = folder / name;
    if (!fs::exists(path, ec))
      return pathToUtf8(path);
  }
  error = "no unused file name in " + dir;
  return {};
}

void removeFile(const std::string& path)
{
  std::error_code ec;
  fs::remove(pathFromUtf8(path), ec);
}

bool trimToLastFragment(const std::string& path)
{
  std::error_code ec;
  const fs::path file = pathFromUtf8(path);
  const uint64_t size = fs::file_size(file, ec);
  if (ec)
    return false;
  uint64_t complete = 0; // end of the last whole moof + mdat pair
  {
    std::ifstream in(file, std::ios::binary);
    uint64_t at = 0;
    std::array<unsigned char, 16> header{};
    while (in && size - at >= 8) {
      in.seekg(static_cast<std::streamoff>(at));
      if (!in.read(reinterpret_cast<char*>(header.data()), 8))
        break;
      uint64_t box = 0;
      for (int i = 0; i < 4; ++i)
        box = box << 8 | header[i];
      const std::string type(reinterpret_cast<const char*>(header.data()) + 4, 4);
      if (box == 1) { // 64-bit size follows the type
        if (!in.read(reinterpret_cast<char*>(header.data()), 8))
          break;
        box = 0;
        for (int i = 0; i < 8; ++i)
          box = box << 8 | header[i];
      }
      if (box < 8 || box > size - at)
        break;
      at += box;
      if (type == "mdat")
        complete = at;
    }
  }
  if (!complete)
    return false;
  if (complete < size)
    fs::resize_file(file, complete, ec);
  return !ec;
}

} // namespace shard

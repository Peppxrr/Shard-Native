// Stand-ins for video files and the desktop. A "video" is a text file that
// starts with "video"; its length in bytes is its length in seconds.
#pragma once

#include "platform/shell.h"
#include "services/media_access.h"
#include "services/text.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace servicestest {

inline void writeFile(const std::string& path, const std::string& text)
{
  std::filesystem::create_directories(shard::ui::services::toPath(path).parent_path());
  std::ofstream(shard::ui::services::toPath(path), std::ios::binary) << text;
}

inline bool fileExists(const std::string& path)
{
  std::error_code ec;
  return std::filesystem::exists(shard::ui::services::toPath(path), ec);
}

// The real core looks for games from its first moment on. It must never attach
// to one that happens to run on the machine under test, so it is told to
// record the screen before it starts.
inline void prepareRealCore(const std::string& userDataDir)
{
  writeFile(shard::ui::services::joinPath(userDataDir, "core/config.json"), R"({"capture":{"mode":"screen","monitor":0}})");
  writeFile(shard::ui::services::joinPath(userDataDir, "games.json"),
            R"({"version":9,"user":[],"discovered":[],"ignoredExes":[]})");
}

class FakeMedia final : public shard::ui::services::MediaAccess {
public:
  bool probe(const std::string& path, shard::media::MediaInfo& info, std::string& error) override
  {
    ++probes;
    const auto text = shard::ui::services::readTextFile(path);
    if (!text || text->rfind("video", 0) != 0) {
      error = "Invalid video";
      return false;
    }
    info = {};
    info.durationSec = static_cast<double>(text->size());
    info.sizeBytes = static_cast<int64_t>(text->size());
    info.video.emplace();
    info.video->width = 1920;
    info.video->height = 1080;
    info.video->fps = 60;
    info.audio = audio;
    return true;
  }
  bool frame(const std::string& path, double, int, int, shard::media::Image& out, std::string& error) override
  {
    if (!fileExists(path)) {
      error = "No file";
      return false;
    }
    out = {2, 2, std::vector<uint8_t>(16, 255)};
    return true;
  }
  bool frames(const std::string& path, const std::vector<double>& secs, int width, int height,
              const std::function<void(size_t, shard::media::Image&&)>& onFrame, std::string& error,
              const shard::media::CancelFn& cancelled) override
  {
    for (size_t i = 0; i < secs.size(); ++i) {
      ++decoded;
      while (hold && !cancelled())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      if (cancelled()) {
        error = "stopped";
        return false;
      }
      shard::media::Image image;
      if (!frame(path, secs[i], width, height, image, error))
        return false;
      onFrame(i, std::move(image));
    }
    return true;
  }
  bool waveform(const std::string&, int, int buckets, std::vector<float>& peaks, std::string&,
                const shard::media::CancelFn&) override
  {
    ++waveforms;
    peaks.assign(static_cast<size_t>(buckets), 0.5f);
    return true;
  }
  bool saveJpeg(const shard::media::Image&, const std::string& path, int, std::string&) override
  {
    writeFile(path, "jpeg");
    return true;
  }
  bool loadImage(const std::string&, shard::media::Image& out, std::string&) override
  {
    out = {2, 2, std::vector<uint8_t>(16, 255)};
    return true;
  }

  std::vector<shard::media::AudioStreamDesc> audio;
  std::atomic<int> probes{0}, decoded{0}, waveforms{0};
  std::atomic<bool> hold{false}; // frames() waits until it is cancelled
};

class FakeShell final : public shard::ui::platform::Shell {
public:
  void setOwner(void*) override {}
  std::optional<std::string> pick(const shard::ui::platform::PickRequest& request) override
  {
    const std::lock_guard lock(mutex);
    requests.push_back(request);
    return answer;
  }
  void cancelPick() override { ++cancelled; }
  void reveal(const std::string& path) override { note("reveal " + path); }
  void openPath(const std::string& path) override { note("open " + path); }
  void openUrl(const std::string& url) override { note("url " + url); }
  void recycle(const std::string& path) override
  {
    if (failRecycle)
      throw std::runtime_error("File busy");
    note("recycle " + path);
    std::filesystem::remove(shard::ui::services::toPath(path));
  }
  void copyText(const std::string& text) override { note("text " + text); }
  void copyFile(const std::string& path) override { note("file " + path); }
  bool drag(const std::string& path, const shard::media::Image&) override
  {
    note("drag " + path);
    return true;
  }
  std::vector<std::string> actions()
  {
    const std::lock_guard lock(mutex);
    return log;
  }

  std::mutex mutex;
  std::optional<std::string> answer;
  std::vector<shard::ui::platform::PickRequest> requests;
  std::vector<std::string> log;
  std::atomic<bool> failRecycle{false};
  std::atomic<int> cancelled{0};

private:
  void note(std::string text)
  {
    const std::lock_guard lock(mutex);
    log.push_back(std::move(text));
  }
};

} // namespace servicestest

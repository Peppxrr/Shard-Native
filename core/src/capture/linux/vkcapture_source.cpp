// Game Capture on Linux: the picture a game shares through obs-vkcapture.
// Only games started with OBS_VKCAPTURE=1 take part; nothing is injected into
// a running one.
#include "capture/hook_source.h"

#include "capture/linux/picture_copy.h"
#include "capture/linux/vkcapture_server.h"
#include "gpu/linux/egl_device.h"
#include "log.h"
#include "media/clock.h"

#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <map>
#include <mutex>
#include <utility>

namespace shard {

namespace {

namespace vk = capture::vkcapture;

// A picture in memory the CPU can read, mapped for as long as it is used.
class Mapping {
public:
  ~Mapping() { close(); }
  Mapping() = default;
  Mapping(const Mapping&) = delete;
  Mapping& operator=(const Mapping&) = delete;

  bool open(const gpu::DmaBufImage& image)
  {
    close();
    const auto& plane = image.planes[0];
    const bool fits = image.planeCount == 1 && plane.stride % 4 == 0 && plane.stride >= image.width * 4;
    const off_t size = ::lseek(plane.fd, 0, SEEK_END);
    const uint64_t needed = uint64_t{plane.offset} + uint64_t{plane.stride} * image.height;
    if (!fits || size <= 0 || static_cast<uint64_t>(size) < needed)
      return false;
    void* memory = ::mmap(nullptr, static_cast<size_t>(size), PROT_READ, MAP_SHARED, plane.fd, 0);
    if (memory == MAP_FAILED)
      return false;
    memory_ = memory;
    size_ = static_cast<size_t>(size);
    fd_ = plane.fd;
    offset_ = plane.offset;
    return true;
  }
  void close()
  {
    if (memory_)
      ::munmap(memory_, size_);
    memory_ = nullptr;
  }
  explicit operator bool() const { return memory_ != nullptr; }

  // The kernel moves the GPU's writes to where the CPU sees them.
  template <class Use>
  void read(const Use& use) const
  {
    sync(DMA_BUF_SYNC_START);
    use(static_cast<const uint8_t*>(memory_) + offset_);
    sync(DMA_BUF_SYNC_END);
  }

private:
  void sync(uint64_t phase) const
  {
    dma_buf_sync request{phase | DMA_BUF_SYNC_READ};
    while (::ioctl(fd_, DMA_BUF_IOCTL_SYNC, &request) != 0 && errno == EINTR) {
    }
  }

  void* memory_ = nullptr;
  size_t size_ = 0;
  uint32_t offset_ = 0;
  int fd_ = -1; // belongs to the shared picture
};

class VkcaptureSource final : public HookSource {
public:
  explicit VkcaptureSource(gpu::EglDevice& device) : device_(device), gl_(device.gl()), copy_(device) {}
  ~VkcaptureSource() override
  {
    vk::Server::instance().setTarget(0, {}, device_.uuid());
    releaseGpu();
  }

  void setTarget(const CaptureSubject& subject) override
  {
    const bool game = subject.kind == CaptureSubject::Kind::Window;
    vk::Server::instance().setTarget(game ? subject.pid : 0, game ? subject.exe : std::string(), device_.uuid());
  }
  void retry() override { vk::Server::instance().retry(); }
  void setDisplayHdr(bool) override {} // the game says itself how its colours are meant

  CaptureSize size() const override
  {
    const uint64_t packed = size_.load(std::memory_order_relaxed);
    return {static_cast<uint32_t>(packed >> 32), static_cast<uint32_t>(packed)};
  }
  // The library does not say which window it draws for.
  std::optional<uintptr_t> hookedWindow() const override { return std::nullopt; }
  HookFacts facts() const override
  {
    if (!size().valid())
      return {};
    return {vk::Server::instance().api(), copied_ ? "shared_memory" : "shared_texture"};
  }

  std::string unavailableReason(uint32_t pid) const override
  {
    if (std::string problem = vk::Server::instance().problem(); !problem.empty())
      return problem;
    // A library that is loaded stays, so only its absence is checked again:
    // loading takes the game a moment after its start.
    std::lock_guard<std::mutex> lock(checksMutex_);
    const int64_t now = mediaNowUs() / 1000;
    std::erase_if(checks_, [&](const auto& entry) { return now - entry.second.atMs > 60000; });
    auto& check = checks_[pid];
    if (!check.atMs || (!check.loaded && now - check.atMs >= 5000)) {
      const char* api = vk::loadedApi(pid);
      check.loaded = !api || *api; // unknown counts as loaded: nothing can be said
      check.atMs = now;
    } else if (check.loaded) {
      check.atMs = now;
    }
    return check.loaded ? "" : "vkcapture_not_enabled";
  }

  void renderTick(int64_t nowUs) override
  {
    if (!device_.attachThread())
      return;
    std::shared_ptr<const vk::SharedPicture> picture = picture_;
    vk::Server::instance().current(picture);
    if (picture != picture_) {
      dropPicture();
      picture_ = std::move(picture);
      if (picture_ && !openPicture())
        vk::Server::instance().unusable(picture_->number);
    }
    if (mapping_) {
      const auto& image = picture_->texture.image;
      const auto plan = capture::planFrameCopy(image.width, image.height, std::nullopt, capture::StreamTransform::None);
      mapping_.read([&](const uint8_t* pixels) {
        copy_.copy(pixels, image.planes[0].stride, image.format, image.width, image.height, plan);
      });
    }
    // The game draws into the same picture again and again and says nothing
    // about it, so every look may find a new one.
    captureUs_ = nowUs;
    ++serial_;
  }

  bool acquire(SourceFrame& frame) override
  {
    const GLuint texture = mapping_ ? copy_.texture() : imported_;
    if (!texture || !picture_)
      return false;
    frame = {};
    frame.texture = gpu::textureView(texture);
    frame.width = picture_->texture.image.width;
    frame.height = picture_->texture.image.height;
    frame.colorSpace = picture_->texture.colorSpace;
    frame.flipY = picture_->texture.flipY;
    frame.serial = serial_;
    frame.captureUs = captureUs_;
    return true;
  }

  void releaseGpu() override
  {
    gpu::EglDevice::Use use(device_);
    if (use)
      dropPicture();
    picture_.reset();
  }

private:
  struct Check {
    int64_t atMs = 0;
    bool loaded = false;
  };

  bool openPicture()
  {
    const auto& image = picture_->texture.image;
    copied_ = picture_->systemMemory;
    if (picture_->systemMemory) {
      const bool plain = image.format == gpu::kDrmXrgb8888 || image.format == gpu::kDrmArgb8888 ||
                         image.format == gpu::kDrmXbgr8888 || image.format == gpu::kDrmAbgr8888;
      if (!plain || !mapping_.open(image)) {
        logLine("[capture][warn] vkcapture: the picture in system memory cannot be read");
        return false;
      }
    } else {
      std::string error;
      imported_ = device_.importTexture(image, error);
      if (!imported_) {
        logFormat("[capture][warn] vkcapture: %s", error.c_str());
        return false;
      }
    }
    size_ = uint64_t{image.width} << 32 | image.height;
    return true;
  }

  void dropPicture()
  {
    size_ = 0;
    mapping_.close();
    if (imported_)
      gl_.DeleteTextures(1, &imported_);
    imported_ = 0;
  }

  gpu::EglDevice& device_;
  const gpu::GlFunctions& gl_;
  std::atomic<uint64_t> size_{0}; // width and height in one number
  std::atomic<bool> copied_{false};

  mutable std::mutex checksMutex_;
  mutable std::map<uint32_t, Check> checks_;

  // Render thread.
  std::shared_ptr<const vk::SharedPicture> picture_;
  GLuint imported_ = 0;
  Mapping mapping_;
  capture::PictureCopy copy_;
  uint64_t serial_ = 0;
  int64_t captureUs_ = 0;
};

} // namespace

std::unique_ptr<HookSource> HookSource::create(gpu::Device& device, const std::string&)
{
  return std::make_unique<VkcaptureSource>(gpu::egl(device));
}

} // namespace shard

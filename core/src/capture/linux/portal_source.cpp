// Desktop and game window capture on Linux: both show the one picture the
// screencast portal gives, since Wayland lets no program read the window of
// another. SourceManager crops the picture to the window (windowSceneCrop).
#include "capture/window_source.h"

#include "capture/linux/desktop_feed.h"
#include "capture/linux/picture_copy.h"
#include "gpu/linux/egl_device.h"
#include "log.h"
#include "platform/window_system.h"

#include <array>
#include <atomic>
#include <deque>
#include <mutex>

namespace shard {

namespace {

using capture::DesktopFeed;
using capture::VideoStream;

// Pictures of the desktop whose memory the GPU may be reading at a time. More
// would only take buffers away from the desktop.
constexpr size_t kMaxReading = 2;

// The newest desktop picture in a texture. Both sources use the same one, so
// it is copied once per frame. Render thread, except for size() and the
// destructor, which runs once no source is left.
class DesktopPicture {
public:
  // The sources of one GPU device share one picture.
  static std::shared_ptr<DesktopPicture> of(gpu::EglDevice& device)
  {
    static std::mutex mutex;
    static std::weak_ptr<DesktopPicture> current;
    std::lock_guard<std::mutex> lock(mutex);
    auto picture = current.lock();
    if (!picture || &picture->device_ != &device) {
      picture = std::make_shared<DesktopPicture>(device);
      current = picture;
    }
    return picture;
  }

  explicit DesktopPicture(gpu::EglDevice& device) : device_(device), gl_(device.gl()), copy_(device)
  {
    std::vector<capture::StreamFormat> formats;
    for (const auto& format : device.importFormats())
      formats.push_back({format.drm, format.modifiers});
    DesktopFeed::instance().setImportFormats(std::move(formats));
  }
  ~DesktopPicture()
  {
    gpu::EglDevice::Use use(device_);
    for (const auto& read : reading_) {
      // Should the stream be busy just now, the buffer stays out until the next
      // format or session.
      DesktopFeed::instance().stream().release(read.number);
      if (use)
        gl_.DeleteSync(read.done);
    }
  }

  CaptureSize size() const
  {
    const uint64_t packed = size_.load(std::memory_order_relaxed);
    if (!packed || shownSession_.load(std::memory_order_relaxed) != DesktopFeed::instance().stream().session())
      return {};
    return {static_cast<uint32_t>(packed >> 32), static_cast<uint32_t>(packed)};
  }

  void tick(int64_t nowUs)
  {
    if (nowUs == lastTickUs_ || !device_.attachThread())
      return;
    lastTickUs_ = nowUs;
    auto& stream = DesktopFeed::instance().stream();
    while (!reading_.empty() && gl_.ClientWaitSync(reading_.front().done, 0, 0) != GL_TIMEOUT_EXPIRED) {
      if (!stream.release(reading_.front().number))
        return; // the stream is busy; there is nothing to read from it either
      gl_.DeleteSync(reading_.front().done);
      reading_.pop_front();
    }
    const uint64_t session = stream.session();
    if (session != shownSession_.load(std::memory_order_relaxed)) {
      size_ = 0;
      seen_ = 0;
      shownSession_ = session;
    }
    if (!session || reading_.size() >= kMaxReading)
      return;
    GLsync done = nullptr;
    stream.read(seen_, [&](const VideoStream::Picture& picture) { return take(picture, done); });
    if (done)
      reading_.push_back({done, seen_});
  }

  bool acquire(SourceFrame& frame)
  {
    if (!size().valid() || !copy_.texture())
      return false;
    frame = {};
    frame.texture = gpu::textureView(copy_.texture());
    frame.width = copy_.width();
    frame.height = copy_.height();
    frame.serial = seen_;
    frame.captureUs = captureUs_;
    return true;
  }

private:
  struct Reading {
    GLsync done = nullptr;
    uint64_t number = 0;
  };

  VideoStream::Outcome take(const VideoStream::Picture& picture, GLsync& done)
  {
    GLuint imported = 0;
    if (picture.memory) {
      std::string error;
      imported = device_.importTexture(*picture.memory, error);
      if (!imported) {
        logFormat("[capture][warn] desktop picture: %s", error.c_str());
        return VideoStream::Outcome::Unusable;
      }
    }
    const bool copied = imported ? copy_.copy(imported, picture.copy)
                                 : copy_.copy(picture.pixels, picture.stride, picture.drm, picture.width,
                                              picture.height, picture.copy);
    if (imported) {
      done = gl_.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      gl_.DeleteTextures(1, &imported);
      gl_.Flush();
    }
    if (copied) {
      captureUs_ = picture.captureUs;
      size_ = uint64_t{copy_.width()} << 32 | copy_.height();
    }
    return done ? VideoStream::Outcome::Reading : VideoStream::Outcome::Copied;
  }

  gpu::EglDevice& device_;
  const gpu::GlFunctions& gl_;
  capture::PictureCopy copy_;
  std::deque<Reading> reading_;
  uint64_t seen_ = 0;
  int64_t captureUs_ = 0;
  int64_t lastTickUs_ = -1;
  std::atomic<uint64_t> size_{0}; // width and height in one number
  std::atomic<uint64_t> shownSession_{0};
};

class PortalSource final : public WindowSource {
public:
  explicit PortalSource(gpu::EglDevice& device) : picture_(DesktopPicture::of(device)) {}
  ~PortalSource() override { DesktopFeed::instance().forget(this); }

  CaptureSize size() const override { return aimed_ ? picture_->size() : CaptureSize{}; }

  void setVisible(bool visible) override
  {
    std::lock_guard<std::mutex> lock(mutex_);
    visible_ = visible;
    publish();
  }

  void captureWindow(uintptr_t window) override
  {
    std::lock_guard<std::mutex> lock(mutex_);
    display_ = false;
    window_ = window;
    publish();
  }

  void captureDisplay(uintptr_t display) override
  {
    std::lock_guard<std::mutex> lock(mutex_);
    display_ = display != 0;
    window_ = 0;
    if (display)
      DesktopFeed::instance().setMonitor(static_cast<int>(display) - 1);
    publish();
  }

  void restart() override { DesktopFeed::instance().restart(); }

  uintptr_t capturedWindow() const override { return picture_->size().valid() ? window_.load() : 0; }

  std::string unavailableReason() const override { return aimed_ ? DesktopFeed::instance().reason() : std::string(); }

  void renderTick(int64_t nowUs) override
  {
    if (aimed_)
      picture_->tick(nowUs);
  }
  bool acquire(SourceFrame& frame) override { return aimed_ && picture_->acquire(frame); }
  // The other source may still show the picture, which ends with the last one.
  void releaseGpu() override { aimed_ = false; }

private:
  void publish()
  {
    // Without window information a game cannot be found on the desktop, and all
    // of it is recorded. With it, a game without a window has nothing to show.
    const bool aimed = display_ || window_ || !platform::windowInfoAvailable();
    aimed_ = aimed;
    DesktopFeed::instance().want(this, {visible_ && aimed, window_});
  }

  std::shared_ptr<DesktopPicture> picture_;
  std::mutex mutex_;
  bool visible_ = true;
  bool display_ = false;
  std::atomic<uintptr_t> window_{0};
  std::atomic<bool> aimed_{false};
};

} // namespace

std::unique_ptr<WindowSource> WindowSource::create(gpu::Device& device)
{
  return std::make_unique<PortalSource>(gpu::egl(device));
}

} // namespace shard

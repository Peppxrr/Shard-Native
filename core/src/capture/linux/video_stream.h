// The PipeWire stream a screencast arrives on.
//
// PipeWire's own thread receives the buffers and keeps the newest one; the
// render thread reads it without ever waiting. A buffer whose picture lies in
// GPU memory is given back only once the GPU has finished reading it.
#pragma once

#include "capture/linux/desktop_stream.h"
#include "capture/linux/portal_protocol.h"
#include "gpu/linux/dma_buf.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct pw_buffer;
struct pw_context;
struct pw_core;
struct pw_stream;
struct pw_thread_loop;
struct spa_pod;
struct spa_source;

namespace shard::capture {

class VideoStream {
public:
  struct Callbacks; // PipeWire's side, in video_stream.cpp

  VideoStream() = default;
  ~VideoStream() { stop(); }
  VideoStream(const VideoStream&) = delete;
  VideoStream& operator=(const VideoStream&) = delete;

  // ---- control thread
  // Takes over `fd`. False when PipeWire could not be reached.
  bool start(int fd, const PortalStream& target, const std::vector<StreamFormat>& importable);
  void stop();
  // True once a running stream broke; it has to be stopped then.
  bool failed() const { return failed_.load(std::memory_order_relaxed); }

  // ---- render thread
  // One picture. Valid only inside the function given to read().
  struct Picture {
    uint32_t width = 0, height = 0; // of the buffer
    uint32_t drm = 0;
    const gpu::DmaBufImage* memory = nullptr; // GPU memory, or
    const uint8_t* pixels = nullptr;          // shared memory
    uint32_t stride = 0;
    FrameCopy copy;
    int64_t captureUs = 0;
  };
  enum class Outcome {
    Copied,  // the memory is not needed any more
    Reading, // the GPU still reads it; release() follows
    Unusable // this GPU cannot read this layout
  };
  // Shows the newest picture when it is not number `seen`, and then updates
  // `seen`. A picture stays available, so a reader that starts later gets the
  // one of a desktop on which nothing moves.
  void read(uint64_t& seen, const std::function<Outcome(const Picture&)>& use);
  // The GPU has finished with picture `number`. False: the stream was busy, try
  // again later.
  bool release(uint64_t number);
  // Changes with every stream, so a reader can drop the pictures of an old one.
  // 0 while there is none.
  uint64_t session() const { return session_.load(std::memory_order_acquire); }

private:
  struct Held {
    pw_buffer* buffer = nullptr;
    uint64_t number = 0;
    bool reading = false;
  };

  // PipeWire's thread.
  void onProcess();
  void onFormat(const spa_pod* format);
  void onRemoveBuffer(pw_buffer* buffer);
  void onWake();
  void fail(const char* what);
  bool describe(pw_buffer* buffer, Picture& picture, gpu::DmaBufImage& image) const;
  std::vector<const spa_pod*> formatParams(std::vector<uint8_t>& storage) const;

  pw_thread_loop* loop_ = nullptr;
  pw_context* context_ = nullptr;
  pw_core* core_ = nullptr;
  pw_stream* stream_ = nullptr;
  spa_source* wake_ = nullptr;
  struct Listeners;
  Listeners* listeners_ = nullptr;

  std::atomic<bool> failed_{false};
  std::atomic<uint64_t> session_{0};

  // Between PipeWire's thread and the render thread, which only tries it.
  // Held while shared memory is uploaded, so the memory cannot go away.
  std::mutex mutex_;
  bool running_ = false;
  FormatOffers offers_;
  struct {
    uint32_t drm = 0;
    uint32_t width = 0, height = 0;
    uint64_t modifier = gpu::kModifierInvalid;
  } format_;
  uint64_t pictures_ = 0; // received since the program started
  std::optional<Held> latest_;
  std::vector<Held> retired_;         // replaced, but still read by the GPU
  std::vector<pw_buffer*> returning_; // to be queued by PipeWire's thread
  bool renegotiate_ = false;
  bool layoutRejected_ = false; // until the next format: pictures come in one the GPU cannot read
};

} // namespace shard::capture

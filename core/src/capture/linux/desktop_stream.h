// Decisions behind the desktop picture of the screencast portal: which pixel
// formats to offer, how a buffer becomes an upright picture, when it was
// captured, and when to ask for, keep or give up a session. No OS calls, so the
// tests run on every platform.
#pragma once

#include "gpu/linux/dma_buf.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shard::capture {

// ---- formats

struct StreamFormat {
  uint32_t drm = 0;
  // Layouts of GPU memory, best first. Empty: shared memory.
  std::vector<uint64_t> modifiers;
  bool operator==(const StreamFormat&) const = default;
};

// What the stream offers to the desktop. A layout the GPU turned out not to
// read is taken off the list, so the next negotiation picks another one and, at
// the end, shared memory.
class FormatOffers {
public:
  // `importable`: formats the GPU reads as DMA-BUFs. Formats Shard cannot show
  // are left out, those it lacks are offered in shared memory.
  explicit FormatOffers(const std::vector<StreamFormat>& importable = {});

  // GPU memory first, then every format in shared memory.
  std::vector<StreamFormat> list() const;
  // False when this layout was not on offer.
  bool reject(uint32_t drm, uint64_t modifier);
  bool sharedMemoryOnly() const;

private:
  std::vector<StreamFormat> formats_;
};

// ---- one buffer

// Values of enum spa_meta_videotransform_value.
enum class StreamTransform : uint32_t {
  None, Rotated90, Rotated180, Rotated270, Flipped, Flipped90, Flipped180, Flipped270
};

struct StreamCrop {
  int x = 0, y = 0;
  uint32_t width = 0, height = 0;
};

// How to copy a buffer upright: output pixel (x, y) shows the buffer's pixel
// origin + x * stepX + y * stepY.
struct FrameCopy {
  uint32_t width = 0, height = 0;
  int originX = 0, originY = 0;
  int stepX[2] = {1, 0};
  int stepY[2] = {0, 1};
};
FrameCopy planFrameCopy(uint32_t bufferWidth, uint32_t bufferHeight, const std::optional<StreamCrop>& crop,
                        StreamTransform transform);

// When the desktop drew a frame, on the media clock. Both of PipeWire's times
// are CLOCK_MONOTONIC nanoseconds, 0 when missing; a time that cannot be meant
// that way is ignored.
int64_t frameTimeUs(int64_t ptsNs, uint64_t queuedNs, int64_t nowUs);

// ---- the session

// Decides when to open and close the portal session. The portal may ask the
// user, so it must not be asked again because a watchdog got impatient, nor
// after the user said no.
class DesktopSession {
public:
  enum class State { Idle, Connecting, Streaming, Denied, Stopped, Failed };
  enum class Action { None, Open, Close, Reopen };

  // Who wants the picture and of which monitor (index in listMonitors()).
  void want(bool wanted, int monitor, int64_t nowMs);
  // The capture watchdog asks for a fresh session.
  void requestRestart() { restartRequested_ = true; }
  // What to do now. Call often.
  Action next(int64_t nowMs);

  void opened(int64_t nowMs);
  void denied();                 // the user closed the dialog
  void stopped();                // the user ended the sharing from the desktop
  void failed(std::string reason, int64_t nowMs);

  State state() const { return state_; }
  int monitor() const { return monitor_; }
  // Reason code for capture.method while there is no picture; "" when only the
  // first frame is missing.
  std::string reason() const;

private:
  void open();

  State state_ = State::Idle;
  bool wanted_ = false;
  int monitor_ = 0;
  int sessionMonitor_ = -1; // the one the session was opened for
  bool restartRequested_ = false;
  int64_t unwantedSinceMs_ = 0;
  int64_t openedMs_ = 0;
  int64_t retryAtMs_ = 0;
  int64_t retryDelayMs_ = 0;
  std::string failure_;
};

} // namespace shard::capture

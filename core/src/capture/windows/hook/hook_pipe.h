// Named pipe on which the hook reports its log lines ("d3d11 shared texture
// capture successful", errors from inside the game).
#pragma once

#include "capture/windows/hook/hook_handle.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace shard::hook {

// Driven by its owner's wait loop: wait on event(), then call read() until it
// returns false. The hook writes from the game's render thread, so lines must
// be taken off the pipe promptly; the large buffer covers short delays.
class HookPipe {
public:
  HookPipe();
  ~HookPipe();
  HookPipe(const HookPipe&) = delete;
  HookPipe& operator=(const HookPipe&) = delete;

  // False with GetLastError() set. ERROR_ACCESS_DENIED means another capture
  // app already serves this process.
  bool open(uint32_t pid);
  void close();
  // nullptr when there is nothing (more) to wait for.
  HANDLE event() const;
  // Completes the pending operation. True with a line in `message`.
  bool read(std::string& message);

private:
  struct State; // stable address for the OVERLAPPED
  std::unique_ptr<State> state_;
};

// "d3d11" from "d3d11 shared texture capture successful"; "" for other lines.
// "gl" is reported as "opengl".
std::string hookApiFromLogLine(std::string_view line);

} // namespace shard::hook

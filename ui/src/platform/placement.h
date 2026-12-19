// Where a window was when it was last seen, and where it can go now: monitors
// come and go and change their size and scale in between.
#pragma once

#include <SDL3/SDL_rect.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui {

// In the system's own coordinates, which are pixels on Windows.
struct Placement {
  SDL_Rect normal = {};            // neither maximised nor snapped
  std::optional<SDL_Rect> snapped; // half or a quarter of a monitor
  float scale = 0;                 // of the monitor it was on; 0: not known
  bool maximized = false;
};

struct DisplayArea {
  SDL_Rect work = {}; // without task bars
  float scale = 1;
};

std::optional<Placement> readPlacement(const std::string& file);
void writePlacement(const std::string& file, const Placement& placement);

// The monitor most of the rectangle is on, else the nearest one. `displays`
// must not be empty.
const DisplayArea& displayOf(const SDL_Rect& rect, const std::vector<DisplayArea>& displays);

// Unchanged if it still works. Otherwise on a monitor that exists, no larger
// than that, and as large to the eye as before.
Placement fitPlacement(Placement placement, const std::vector<DisplayArea>& displays);

// The place a window has when it is neither maximised nor full screen. X11 may
// report the new size before it says that the window is maximised, so a place
// only counts once it has lasted a moment.
class FloatingRect {
public:
  void floating(const SDL_Rect& rect, uint64_t milliseconds);
  void fixed(uint64_t milliseconds); // maximised, minimised or full screen
  const SDL_Rect& rect() const { return fixed_ ? settled_ : current_; }

private:
  SDL_Rect settled_ = {}, current_ = {};
  uint64_t since_ = 0;
  bool known_ = false, fixed_ = false;
};

} // namespace shard::ui

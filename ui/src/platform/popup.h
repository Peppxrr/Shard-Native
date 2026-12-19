// The small card in the corner of the screen that confirms a saved clip or a
// recording, also over a game. It never takes the focus, lets clicks through
// and exists only while it is shown.
#pragma once

#include "shard/media/previews.h"

#include <cstdint>
#include <memory>
#include <string>

namespace shard::ui::platform {

struct PopupColor {
  uint8_t r = 0, g = 0, b = 0, a = 255;
  bool operator==(const PopupColor&) const = default;
};

// Sizes in dp: physical pixels at 100% scaling.
struct PopupStyle {
  PopupColor background{0x1c, 0x1d, 0x1f, 0xff};
  PopupColor border{0x46, 0x4a, 0x4f, 0xff};
  PopupColor text{0xec, 0xed, 0xee, 0xff};
  PopupColor accent{0x7e, 0xa4, 0xf7, 0xff};    // clips
  PopupColor recording{0xe5, 0x48, 0x4d, 0xff}; // recording started and stopped
  PopupColor neutral{0x8b, 0x90, 0x97, 0xff};   // what is being captured
  float margin = 18;      // to the corner of the work area
  float height = 44;
  float padding = 14;
  float radius = 8;
  float gap = 10;         // symbol to text
  float symbol = 16;
  float fontSize = 14;
  float maxWidth = 560;   // longer text ends in "..."
  bool operator==(const PopupStyle&) const = default;
};

enum class PopupKind { Clip, Recording, RecordingStopped, Capture };

struct PopupMessage {
  std::string text;
  PopupKind kind = PopupKind::Clip;
};

struct PopupOptions {
  std::string fontFile; // the app's own; the system's when missing
  bool topmost = true;  // off for tests
};

class Popup {
public:
  virtual ~Popup() = default;
  // Any thread. A message that is still showing is replaced in place, so the
  // newest one is always seen at once.
  virtual void show(const PopupMessage& message) = 0;
  virtual void setStyle(const PopupStyle& style) = 0;
};

// Null where the system has no such window; messages are then shown as system
// notifications.
std::unique_ptr<Popup> createPopup(PopupOptions options);

// The card as a picture with premultiplied alpha, `scale` pixels per dp. Empty
// when it cannot be drawn.
media::Image drawPopup(const PopupMessage& message, const PopupStyle& style, const PopupOptions& options, float scale);

} // namespace shard::ui::platform

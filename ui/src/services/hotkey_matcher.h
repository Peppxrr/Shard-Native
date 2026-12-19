// Key presses to hotkeys, and key presses to a new accelerator. Pure; the
// keyboard layout comes in as functions.
#pragma once

#include "platform/keyboard_hook.h"
#include "services/app_services.h"

namespace shard::ui::services {

struct KeyLayout {
  std::function<uint32_t(char32_t)> keyForCharacter;
  std::function<std::string(uint32_t vk)> characterOfKey;
  static KeyLayout system();
};

class HotkeyMatcher {
public:
  // Returns one status per hotkey. An empty accelerator is fine: it is off.
  std::vector<HotkeyStatus> set(const std::vector<contract::HotkeyEntry>& hotkeys, const KeyLayout& layout);
  // Keys worth watching.
  std::vector<uint32_t> keys() const;
  // Id of the hotkey this press means, empty for none. Modifiers must match
  // exactly. Holding a key triggers once.
  std::string match(const platform::KeyPress& press) const;

private:
  struct Binding {
    std::string id;
    platform::KeyPress press;
  };
  std::vector<Binding> bindings_;
};

// "Plus" instead of "+", upper case letters: how a key is written in an
// accelerator. Empty when the key cannot be a hotkey.
std::string acceleratorKey(uint32_t vk, const KeyLayout& layout);

// Follows the keys pressed while a new hotkey is chosen. Nullopt: nothing to
// show. Captured and Cancelled end the capture.
std::optional<HotkeyCapture> captureKey(const platform::KeyPress& press, const KeyLayout& layout, bool linux);

} // namespace shard::ui::services

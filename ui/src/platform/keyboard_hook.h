// Sees key presses while any window has the focus, without taking them away
// from other programs. Windows only; Wayland shows the keyboard to nobody but
// the focused window, so Linux goes through platform/shortcuts.h.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui::platform {

struct KeyPress {
  uint32_t vk = 0; // Windows virtual-key code
  bool ctrl = false;
  bool alt = false;
  bool shift = false;
  bool meta = false;
  bool down = true;
  bool repeat = false; // the key was down already
  bool operator==(const KeyPress&) const = default;
};

class KeyboardHook {
public:
  // On the hook's own thread, after the system has moved on with the key.
  using Handler = std::function<void(const KeyPress&)>;

  virtual ~KeyboardHook() = default;

  // Only presses of these keys are reported. Nothing else leaves the hook.
  virtual void watch(const std::vector<uint32_t>& keys) = 0;
  // While on and one of our windows has the focus, every key is reported,
  // including releases, and reaches no window. For reading a new hotkey.
  virtual void setExclusive(bool exclusive) = 0;
  // Windows removes a hook silently when it once answered too late, for
  // example around sleep.
  virtual void reinstall() = 0;
  virtual bool installed() const = 0;
};

// Null where the system has none. Installed when this returns.
std::unique_ptr<KeyboardHook> createKeyboardHook(KeyboardHook::Handler handler);

// The key that types `character` on the current layout, 0 when there is none.
uint32_t keyForCharacter(char32_t character);
// What the key types on the current layout without modifiers, UTF-8, empty for
// keys that type nothing.
std::string characterOfKey(uint32_t vk);

} // namespace shard::ui::platform

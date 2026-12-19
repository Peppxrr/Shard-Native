// Hotkey combinations as text: what may be assigned, how it is written, and
// which hotkeys collide. Accelerators keep the format of existing settings
// files ("Ctrl+Shift+F8").
#pragma once

#include "shard/contract/settings.h"

#include <cstdint>
#include <string>
#include <vector>

namespace shard::ui::services {

// Order-independent, lower-case form for comparing accelerators.
std::string normalizeAccelerator(const std::string& accelerator);

// Label of the entry in `hotkeys` that already uses `accelerator`, skipping
// `exceptId`; empty when it is free.
std::string hotkeyConflict(const std::vector<contract::HotkeyEntry>& hotkeys, const std::string& accelerator,
                           const std::string& exceptId);

struct Modifiers {
  bool ctrl = false;
  bool alt = false;
  bool shift = false;
  bool meta = false; // Windows / Super key
  bool operator==(const Modifiers&) const = default;
};

// "Ctrl+Alt+Shift+" prefix in the order the app always writes it.
std::string modifierText(const Modifiers& modifiers);

struct KeyName {
  uint32_t vk;
  const char* name;
};

// Accelerator name of a Windows virtual-key code, "" for keys that cannot be a
// hotkey (modifiers, IME keys). Letters and digits are handled; keys that
// depend on the keyboard layout (OEM keys) come from the platform.
std::string virtualKeyName(uint32_t vk);
bool isModifierKey(uint32_t vk);

} // namespace shard::ui::services

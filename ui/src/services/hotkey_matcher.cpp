#include "services/hotkey_matcher.h"

#include "services/hotkey_rules.h"
#include "services/text.h"

// The parser of the elevated core's own hook, so that a hotkey means the same
// key whichever of the two is listening.
#include "../../../core/src/hotkey_combo.h"

#include <algorithm>

namespace shard::ui::services {

std::vector<HotkeyStatus> HotkeyMatcher::set(const std::vector<contract::HotkeyEntry>& hotkeys, const KeyLayout& layout)
{
  bindings_.clear();
  std::vector<HotkeyStatus> statuses;
  for (const auto& hotkey : hotkeys) {
    HotkeyStatus status{hotkey.id, hotkey.accelerator, true, {}};
    if (!trimText(hotkey.accelerator).empty()) {
      HotkeyCombo combo;
      std::string error;
      if (parseHotkeyCombo(hotkey.accelerator, combo, error, layout.keyForCharacter)) {
        bindings_.push_back({hotkey.id, {combo.vk, combo.ctrl, combo.alt, combo.shift, combo.win, true, false}});
      } else {
        status.ok = false;
        status.error = "This key is not known and will be ignored";
      }
    }
    statuses.push_back(std::move(status));
  }
  return statuses;
}

std::vector<uint32_t> HotkeyMatcher::keys() const
{
  std::vector<uint32_t> keys;
  for (const auto& binding : bindings_)
    keys.push_back(binding.press.vk);
  return keys;
}

std::string HotkeyMatcher::match(const platform::KeyPress& press) const
{
  for (const auto& binding : bindings_)
    if (binding.press == press) // also: down, not repeated
      return binding.id;
  return {};
}

std::string acceleratorKey(uint32_t vk, const KeyLayout& layout)
{
  if (std::string name = virtualKeyName(vk); !name.empty())
    return name;
  const std::string character = layout.characterOfKey ? layout.characterOfKey(vk) : std::string();
  return character == "+" ? "Plus" : character;
}

std::optional<HotkeyCapture> captureKey(const platform::KeyPress& press, const KeyLayout& layout, bool linux)
{
  using Kind = HotkeyCapture::Kind;
  Modifiers held{press.ctrl, press.alt, press.shift, press.meta};
  if (isModifierKey(press.vk)) {
    const auto is = [&](uint32_t any, uint32_t left, uint32_t right) {
      return press.vk == any || press.vk == left || press.vk == right;
    };
    if (press.down) {
      held.ctrl |= is(0x11, 0xa2, 0xa3);
      held.alt |= is(0x12, 0xa4, 0xa5);
      held.shift |= is(0x10, 0xa0, 0xa1);
    }
    return HotkeyCapture{Kind::Pressing, modifierText(held), {}};
  }
  if (!press.down || press.repeat)
    return std::nullopt;
  if (press.vk == 0x1b)
    return HotkeyCapture{Kind::Cancelled, {}, {}};
  if (press.meta)
    return HotkeyCapture{Kind::Rejected, {},
                         std::string("Use Ctrl, Alt or Shift instead of the ") + (linux ? "Super" : "Windows") + " key."};
  const std::string key = acceleratorKey(press.vk, layout);
  if (key.empty())
    return std::nullopt;
  return HotkeyCapture{Kind::Captured, modifierText(held) + key, {}};
}

} // namespace shard::ui::services

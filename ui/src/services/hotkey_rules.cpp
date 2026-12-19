#include "services/hotkey_rules.h"

#include "services/text.h"

#include <algorithm>

namespace shard::ui::services {

std::string normalizeAccelerator(const std::string& accelerator)
{
  std::vector<std::string> parts;
  size_t start = 0;
  for (;;) {
    const size_t plus = accelerator.find('+', start);
    std::string part = lowerText(trimText(accelerator.substr(start, plus - start)));
    if (part == "control" || part == "commandorcontrol" || part == "cmdorctrl")
      part = "ctrl";
    parts.push_back(std::move(part));
    if (plus == std::string::npos)
      break;
    start = plus + 1;
  }
  std::sort(parts.begin(), parts.end());
  std::string out;
  for (const auto& part : parts)
    out += (out.empty() ? "" : "+") + part;
  return out;
}

std::string hotkeyConflict(const std::vector<contract::HotkeyEntry>& hotkeys, const std::string& accelerator,
                           const std::string& exceptId)
{
  if (trimText(accelerator).empty())
    return {};
  const std::string wanted = normalizeAccelerator(accelerator);
  for (const auto& hotkey : hotkeys)
    if (hotkey.id != exceptId && !hotkey.accelerator.empty() && normalizeAccelerator(hotkey.accelerator) == wanted)
      return hotkey.label.empty() ? hotkey.accelerator : hotkey.label;
  return {};
}

std::string modifierText(const Modifiers& modifiers)
{
  std::string out;
  if (modifiers.ctrl)
    out += "Ctrl+";
  if (modifiers.alt)
    out += "Alt+";
  if (modifiers.shift)
    out += "Shift+";
  return out;
}

bool isModifierKey(uint32_t vk)
{
  return vk == 0x10 || vk == 0x11 || vk == 0x12 || vk == 0x5b || vk == 0x5c || (vk >= 0xa0 && vk <= 0xa5);
}

std::string virtualKeyName(uint32_t vk)
{
  if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
    return std::string(1, static_cast<char>(vk));
  if (vk >= 0x70 && vk <= 0x87)
    return "F" + std::to_string(vk - 0x70 + 1);
  if (vk >= 0x60 && vk <= 0x69)
    return "num" + std::to_string(vk - 0x60);
  static constexpr KeyName kNames[] = {
      {0x08, "Backspace"},  {0x09, "Tab"},        {0x0d, "Enter"},          {0x13, "Pause"},
      {0x14, "CapsLock"},   {0x20, "Space"},      {0x21, "PageUp"},         {0x22, "PageDown"},
      {0x23, "End"},        {0x24, "Home"},       {0x25, "Left"},           {0x26, "Up"},
      {0x27, "Right"},      {0x28, "Down"},       {0x2c, "PrintScreen"},    {0x2d, "Insert"},
      {0x2e, "Delete"},     {0x5d, "ContextMenu"},{0x6a, "nummult"},        {0x6b, "numadd"},
      {0x6d, "numsub"},     {0x6e, "numdec"},     {0x6f, "numdiv"},         {0x90, "NumLock"},
      {0x91, "ScrollLock"}, {0xad, "VolumeMute"}, {0xae, "VolumeDown"},     {0xaf, "VolumeUp"},
      {0xb0, "MediaNextTrack"}, {0xb1, "MediaPreviousTrack"}, {0xb2, "MediaStop"}, {0xb3, "MediaPlayPause"},
  };
  for (const auto& entry : kNames)
    if (entry.vk == vk)
      return entry.name;
  return {};
}

} // namespace shard::ui::services

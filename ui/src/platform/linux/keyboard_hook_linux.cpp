// Wayland shows key presses only to the focused window, so there is no hook;
// hotkeys go through the core (KDE) or the shortcuts portal. The key codes are
// still the Windows ones the settings and the matcher use.
#include "platform/keyboard_hook.h"

namespace shard::ui::platform {

std::unique_ptr<KeyboardHook> createKeyboardHook(KeyboardHook::Handler)
{
  return nullptr;
}

// A US layout: Linux gives an application no layout-independent key codes.
uint32_t keyForCharacter(char32_t c)
{
  if (c >= U'a' && c <= U'z')
    return static_cast<uint32_t>(c - U'a' + U'A');
  if ((c >= U'A' && c <= U'Z') || (c >= U'0' && c <= U'9'))
    return static_cast<uint32_t>(c);
  switch (c) {
  case U';': return 0xba;
  case U'=': return 0xbb;
  case U',': return 0xbc;
  case U'-': return 0xbd;
  case U'.': return 0xbe;
  case U'/': return 0xbf;
  case U'`': return 0xc0;
  case U'[': return 0xdb;
  case U'\\': return 0xdc;
  case U']': return 0xdd;
  case U'\'': return 0xde;
  default: return 0;
  }
}

std::string characterOfKey(uint32_t vk)
{
  if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z'))
    return std::string(1, static_cast<char>(vk >= 'A' ? vk - 'A' + 'a' : vk));
  for (const char c : std::string(";=,-./`[\\]'"))
    if (keyForCharacter(static_cast<char32_t>(c)) == vk)
      return std::string(1, c);
  return {};
}

} // namespace shard::ui::platform

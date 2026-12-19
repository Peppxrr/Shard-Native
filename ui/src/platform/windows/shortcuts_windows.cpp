#include "platform/shortcuts.h"

namespace shard::ui::platform {

std::unique_ptr<ShortcutPortal> createShortcutPortal(std::function<void(const std::string&)>)
{
  return nullptr; // Windows has the keyboard hook
}

} // namespace shard::ui::platform

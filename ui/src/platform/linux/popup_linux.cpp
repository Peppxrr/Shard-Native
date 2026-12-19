// Wayland lets no client place its own window over a game, and drawing text
// would need a font engine of its own here. Clip messages go to the desktop's
// notifications instead (see desktop_linux.cpp).
#include "platform/popup.h"

namespace shard::ui::platform {

std::unique_ptr<Popup> createPopup(PopupOptions)
{
  return nullptr;
}

media::Image drawPopup(const PopupMessage&, const PopupStyle&, const PopupOptions&, float)
{
  return {};
}

} // namespace shard::ui::platform

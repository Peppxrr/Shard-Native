// The theme engine as the Settings page wants it.
#pragma once

#include "app/pages/settings/sources.h"

namespace shard::ui::themes {
class ThemeEngine;
}

namespace shard::ui::app {

// `engine` has to live longer.
std::unique_ptr<settings::ThemeCatalog> themeCatalog(themes::ThemeEngine& engine);

} // namespace shard::ui::app

#pragma once

#include "ui_test_util.h"

#include <filesystem>

namespace themetest {

// With the whole app and its sample data, drawn without a window.
void testEngine(shard::ui::Runtime& ui, const std::filesystem::path& userData);
void testPopovers(shard::ui::Runtime& ui);
// `pictures`: compare with the ones in golden/ too.
void testBuiltins(shard::ui::Runtime& ui, bool pictures);

} // namespace themetest

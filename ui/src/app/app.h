// What every page shares: the services, remembered view state and moving
// between pages. Set up by registerApp() and valid for the life of the runtime.
#pragma once

#include "services/app_services.h"

#include <nlohmann/json.hpp>

#include <string>

namespace shard::ui {
class Runtime;
}
namespace shard::ui::themes {
class ThemeEngine;
}

namespace shard::ui::app {

services::AppServices& services();
themes::ThemeEngine& themes();

// Epoch milliseconds. Fixed in pictures, so use this and not the clock.
double nowMs();

// View state that is not a setting: open tab, pane width, sidebar, sort order.
// Saved in <user data>/ui-state.json shortly after a change. Keys are
// "<page>.<name>".
template <class T> T recall(const std::string& key, T fallback);
void remember(const std::string& key, nlohmann::json value);

void openSettings(const std::string& section);

// For the "dragstart" of a clip: lets the user drop its file into another
// program. Returns when that is over, without a click on what was dragged.
void dragClipOut(Runtime& runtime, const std::string& id);

namespace detail {
const nlohmann::json* remembered(const std::string& key);
}

template <class T> T recall(const std::string& key, T fallback)
{
  const nlohmann::json* value = detail::remembered(key);
  if (!value)
    return fallback;
  try {
    return value->get<T>();
  } catch (const nlohmann::json::exception&) {
    return fallback; // written by another version
  }
}

} // namespace shard::ui::app

// The updater in the app. It is opened before the window, because an update the
// user scheduled for this start is installed instead of opening Shard, and
// closed before the services end.
#pragma once

#include "update/update_service.h"

#include <functional>
#include <optional>
#include <string>

namespace shard::ui {

class Runtime;

namespace app {

// False: an update is being installed and waits for this process to end.
bool openUpdates(const std::string& userData, const std::optional<std::string>& feed);
// Hands the updater to the Settings page and the sidebar; before either exists.
void provideUpdates();
// Once window and services exist: checks begin, and updates can be installed.
// `relaunch` starts Shard again after it has ended.
void startUpdates(Runtime& runtime, std::function<void()> relaunch);
void closeUpdates();

// What the updater asks the app to do, for tests.
update::ShellHooks updateHooks();

} // namespace app
} // namespace shard::ui

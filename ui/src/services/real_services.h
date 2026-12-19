// The application behind app_services.h: starts the core, owns the library,
// settings, hotkeys, tray and popups, and ties them together.
#pragma once

#include "platform/keyboard_hook.h"
#include "platform/popup.h"
#include "services/app_services.h"
#include "services/media_access.h"

namespace shard::ui::services {

struct AppServicesOptions {
  std::string userDataDir; // created when missing
  std::string appDir;      // folder of the program; shardcore is found from here
  std::string assetsDir;   // ui/assets
  std::string version;
  Executor executor;
  // Arranges for the program to start again, for restartApp(). Called when
  // the services have stopped. Empty: restarting is refused.
  std::function<void()> relaunch;

  // Tray icon, popups, hotkeys and the clip sound.
  bool desktop = true;
  // What outlives the app: the login entry, the Vulkan layer and the Recording
  // priority task. Off for tests, and for development builds, which would take
  // these over from an installed Shard.
  bool machine = true;

  // Replaced by tests. Empty: the real thing.
  std::unique_ptr<MediaAccess> media;
  std::string corePath;
  std::vector<std::string> coreArgs; // tests: --user-games-only
  std::function<std::unique_ptr<platform::KeyboardHook>(platform::KeyboardHook::Handler)> createHook;
  std::function<void(const platform::PopupMessage&)> popup;
};

// Reads the settings, so getters and pages work before start(). Destroying the
// services without shutdown() runs the orderly end there and then, which can
// take a few seconds while a recording is finished.
std::unique_ptr<AppServices> createAppServices(AppServicesOptions options);

// The orderly end for when the event loop has already stopped: waits for it
// and runs the services' callbacks on this thread meanwhile. Call it while
// whatever those callbacks reach, pages included, still exists.
void finishAppServices(AppServices& services);

// The user data folder: the installed app's own, or a separate one for a
// program that runs from a build folder, so that development never touches the
// clips and settings of an installed Shard.
struct UserDataChoice {
  std::string folder;
  bool development = false;
};
UserDataChoice chooseUserData(const std::string& appDir);

// The VERSION file's version.
std::string appVersion();

} // namespace shard::ui::services

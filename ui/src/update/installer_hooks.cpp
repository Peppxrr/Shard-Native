#include "installer_hooks.h"

#include "electron_migration.h"

#include "shard/util/paths.h"

#include "Velopack.h"

namespace shard::update {

namespace {

InstallLocation gLocation;

void beforeUninstall(void*, const char*)
{
  removeRegistrations(gLocation);
  std::error_code error;
  if (std::filesystem::exists(gLocation.binaries / "shard.exe", error)) // not a test program
    forgetKeptOldApp(util::userDataDir());
}

} // namespace

void runInstallerHooks()
{
  const auto location = locateInstallation(currentExecutable());
  if (!location)
    return;
  // Without permission to write to its folder the library would set up a
  // second one in %LOCALAPPDATA%\Shard. The hooks come before that.
  if (!startedForHook() && !canUpdate(*location)) {
    setApplicationId();
    return;
  }
  gLocation = *location;
  const auto utf8 = [](const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
  };
  std::string root = utf8(location->root), updater = utf8(location->updater), packages = utf8(location->packages),
              manifest = utf8(location->manifest), binaries = utf8(location->binaries);
  vpkc_locator_config_t locator{};
  locator.RootAppDir = root.data();
  locator.UpdateExePath = updater.data();
  locator.PackagesDir = packages.data();
  locator.ManifestPath = manifest.data();
  locator.CurrentBinaryDir = binaries.data();
  locator.IsPortable = location->portable;
  vpkc_app_set_locator(&locator);
  // The library would install any downloaded package here. Shard installs
  // one only after the user chose to, see UpdateService::beforeLaunch().
  vpkc_app_set_auto_apply_on_startup(false);
  vpkc_app_set_hook_before_uninstall(&beforeUninstall);
  vpkc_app_run(nullptr);
}

} // namespace shard::update

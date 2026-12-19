#include "../../installer_hooks.h"

namespace shard::update {

std::filesystem::path installerLogFile(const std::string& appId)
{
  std::error_code error;
  return std::filesystem::temp_directory_path(error) / ("velopack_" + appId + ".log");
}

bool startedForHook()
{
  return false;
}

void setApplicationId() {}

// An AppImage is removed by deleting the file; there is no uninstaller.
void removeRegistrations(const InstallLocation&) {}
void offerUninstallChoices() {}
bool startUninstaller(const InstallLocation&)
{
  return false;
}

} // namespace shard::update

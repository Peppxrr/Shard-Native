#include "update/electron_migration.h"

namespace shard::update {

// The Electron AppImage was never installed: there is nothing to uninstall.
// Users replace the file themselves, and both apps use ~/.config/Shard.
std::unique_ptr<ElectronMigration> openElectronMigration(const std::filesystem::path&,
                                                         std::function<void(const std::string&, const std::string&)>)
{
  return nullptr;
}

} // namespace shard::update

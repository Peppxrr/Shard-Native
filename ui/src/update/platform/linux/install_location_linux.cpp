#include "../../install_location.h"

#include <cstdlib>
#include <system_error>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

fs::path variable(const char* name)
{
  const char* value = std::getenv(name);
  return value ? fs::path(value) : fs::path();
}

} // namespace

fs::path currentExecutable()
{
  std::error_code error;
  return fs::read_symlink("/proc/self/exe", error);
}

// Inside the mounted AppImage: <mount>/usr/bin/{shard,UpdateNix,sq.version}.
std::optional<InstallLocation> locateInstallation(const fs::path& executable)
{
  const fs::path binaries = executable.parent_path();
  InstallLocation location;
  location.root = variable("APPIMAGE");
  location.updater = binaries / "UpdateNix";
  location.manifest = binaries / "sq.version";
  location.binaries = binaries;
  std::error_code error;
  if (!fs::is_regular_file(location.root, error) || !fs::is_regular_file(location.updater, error) ||
      !fs::is_regular_file(location.manifest, error))
    return std::nullopt;
  // The library would use /var/tmp/velopack, which every local user can
  // create first and fill with their own packages.
  fs::path cache = variable("XDG_CACHE_HOME");
  if (!cache.is_absolute())
    cache = variable("HOME") / ".cache";
  if (!cache.is_absolute())
    return std::nullopt;
  location.packages = cache / "Shard" / "packages";
  return location;
}

// The packages are in the user's cache, and UpdateNix asks for permission
// itself when it may not replace the AppImage.
bool canUpdate(const InstallLocation&)
{
  return true;
}

// There is no hook on Linux, and a file in use can be replaced.
bool hookInUse(const InstallLocation&)
{
  return false;
}

} // namespace shard::update

#include "shard/util/paths.h"

#include "shard/util/json.h"

#include <cstdlib>
#include <filesystem>

namespace shard::util {

namespace fs = std::filesystem;

namespace {

std::string env(const char* name)
{
  const char* value = std::getenv(name);
  return value ? std::string(value) : std::string();
}

} // namespace

std::string userDataDir()
{
#ifdef _WIN32
  std::string base = env("APPDATA");
  if (base.empty()) {
    const std::string profile = env("USERPROFILE");
    base = profile.empty() ? "." : (fs::path(profile) / "AppData" / "Roaming").string();
  }
  return (fs::path(base) / "Shard").string();
#else
  std::string base = env("XDG_CONFIG_HOME");
  if (base.empty()) {
    const std::string home = env("HOME");
    base = home.empty() ? "." : (fs::path(home) / ".config").string();
  }
  return (fs::path(base) / "Shard").string();
#endif
}

std::string settingsFilePath()
{
  return (fs::path(userDataDir()) / "settings.json").string();
}

std::string libraryDatabasePath()
{
  return (fs::path(userDataDir()) / "library.db").string();
}

std::string themesDir()
{
  return (fs::path(userDataDir()) / "Themes").string();
}

std::string gamesJsonPath()
{
  return (fs::path(userDataDir()) / "games.json").string();
}

std::string coreConfigDir()
{
  return (fs::path(userDataDir()) / "core").string();
}

std::string storageBaseDir(const std::string& clipsDirSetting)
{
  const std::string base = trimAscii(clipsDirSetting);
  return base.empty() ? userDataDir() : base;
}

std::string storageBaseDir(const contract::StorageSettings& storage)
{
  return storageBaseDir(storage.clipsDir);
}

std::string clipsDir(const std::string& clipsDirSetting)
{
  return (fs::path(storageBaseDir(clipsDirSetting)) / "clips").string();
}

std::string editorDir(const std::string& clipsDirSetting)
{
  return (fs::path(storageBaseDir(clipsDirSetting)) / "editor").string();
}

std::string recordingsDir(const std::string& clipsDirSetting)
{
  return (fs::path(storageBaseDir(clipsDirSetting)) / "recordings").string();
}

std::string pathKey(const std::string& file)
{
  std::error_code ec;
  fs::path p = fs::absolute(file, ec);
  if (ec)
    p = fs::path(file);
  p = p.lexically_normal();
  std::string text = p.string();
#ifdef _WIN32
  text = toLowerAscii(text);
#endif
  return text;
}

} // namespace shard::util

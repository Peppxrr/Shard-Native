// User-data paths shared by shardcore and shard.
//
// Electron userData is %APPDATA%\Shard on Windows and ~/.config/Shard on
// Linux (XDG_CONFIG_HOME respected); settings.json, library.db, themes/ and
// the core/ config directory keep exactly those locations so existing users
// keep their data.
#pragma once

#include "shard/contract/settings.h"

#include <string>

namespace shard::util {

std::string userDataDir();
std::string settingsFilePath();
std::string libraryDatabasePath();
std::string themesDir();
std::string gamesJsonPath();
std::string coreConfigDir();

// Storage layout: a user-chosen base dir (settings.storage.clipsDir, default
// "" = userData) gets clips/, editor/ and recordings/ subfolders.
std::string storageBaseDir(const contract::StorageSettings& storage);
std::string storageBaseDir(const std::string& clipsDirSetting);
std::string clipsDir(const std::string& clipsDirSetting);
std::string editorDir(const std::string& clipsDirSetting);
std::string recordingsDir(const std::string& clipsDirSetting);

// Case-normalized path key for lock maps: resolved and lowercased on Windows,
// resolved on Linux.
std::string pathKey(const std::string& file);

} // namespace shard::util

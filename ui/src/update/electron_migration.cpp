#include "electron_migration.h"

#include <nlohmann/json.hpp>

#include <ctime>
#include <fstream>
#include <random>
#include <sstream>
#include <system_error>

namespace shard::update {

namespace fs = std::filesystem;

namespace {

// What cannot be rebuilt if the old uninstaller misbehaves. Clips and themes
// are not copied: they are large and nothing deletes them.
constexpr const char* kBackedUp[] = {"settings.json", "games.json",   "library.db",
                                     "library.db-wal", "library.db-shm", "updates.json"};

fs::path fromUtf8(const std::string& text)
{
  return fs::path(std::u8string(text.begin(), text.end()));
}

std::string toUtf8(const fs::path& path)
{
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

// The program of a command line: the quoted first part, or everything up to
// the first ".exe" for an unquoted path with spaces.
fs::path commandProgram(const std::string& command)
{
  const size_t start = command.find_first_not_of(" \t");
  if (start == std::string::npos)
    return {};
  if (command[start] == '"') {
    const size_t end = command.find('"', start + 1);
    return end == std::string::npos ? fs::path() : fromUtf8(command.substr(start + 1, end - start - 1));
  }
  std::string lower = command;
  for (char& c : lower)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  const size_t extension = lower.find(".exe", start);
  return fromUtf8(extension == std::string::npos ? command.substr(start) : command.substr(start, extension + 4 - start));
}

std::string stamp(std::chrono::system_clock::time_point when)
{
  const std::time_t time = std::chrono::system_clock::to_time_t(when);
  std::tm parts{};
#ifdef _WIN32
  gmtime_s(&parts, &time);
#else
  gmtime_r(&time, &parts);
#endif
  char text[32];
  std::strftime(text, sizeof text, "%Y-%m-%d-%H%M%S", &parts);
  return text;
}

bool startWithWindows(const fs::path& settingsFile)
{
  std::ifstream in(settingsFile, std::ios::binary);
  const nlohmann::json settings = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
  if (!settings.is_object() || !settings.contains("app") || !settings["app"].is_object())
    return false;
  const auto& value = settings["app"].value("startWithWindows", nlohmann::json(false));
  return value.is_boolean() && value.get<bool>();
}

bool isFile(const fs::path& path)
{
  std::error_code error;
  return fs::is_regular_file(path, error);
}

// Copies keep the time of their source, so equal size and time mean that
// nothing was written since.
bool sameFile(const fs::path& a, const fs::path& b)
{
  std::error_code first, second;
  return isFile(a) && isFile(b) && fs::file_size(a, first) == fs::file_size(b, second) && !first && !second &&
         fs::last_write_time(a, first) == fs::last_write_time(b, second) && !first && !second;
}

void copyWithTime(const fs::path& from, const fs::path& to)
{
  fs::copy_file(from, to);
  fs::last_write_time(to, fs::last_write_time(from));
}

constexpr const char* kStillInstalled =
    "The old Shard app is still installed. Remove it now, or keep both (only run one at a time).";
constexpr auto kPoll = std::chrono::milliseconds(500);
constexpr const char* kTemporaryPrefix = "shard-migration-";
// The uninstaller looks for running copies of Shard by the install folder, but
// where PowerShell is blocked by image name only, and then it would end the
// new shard.exe, which has the same one. It skips the search altogether when
// its own process has that name, so move() searches instead.
constexpr const char* kTemporaryName = "Shard.exe";

void removeTemporary(const fs::path& uninstaller)
{
  // Never recursively: the path may come from a file.
  std::error_code error;
  fs::remove(uninstaller, error);
  fs::remove(uninstaller.parent_path(), error);
}

} // namespace

ElectronMigration::ElectronMigration(MigrationOptions options)
    : options_(std::move(options)), stateFile_(options_.userData / "migration.json")
{
}

void ElectronMigration::log(const std::string& severity, const std::string& message) const
{
  if (options_.log)
    options_.log(severity, "[migration] " + message);
}

// The one-click per-user installer always put Shard here. Nothing else is ever
// removed, so that a stray or forged entry can never make this run another
// program or delete another folder.
fs::path ElectronMigration::oldFolder() const
{
  return options_.system->localAppData() / "Programs" / "Shard";
}

fs::path ElectronMigration::oldUninstaller() const
{
  return oldFolder() / "Uninstall Shard.exe";
}

ElectronMigration::Record ElectronMigration::read() const
{
  Record record;
  if (uninstaller_) { // whatever the file says
    record.started = running_;
    return record;
  }
  std::ifstream in(stateFile_, std::ios::binary);
  const nlohmann::json state = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
  if (!state.is_object() || !state.contains("electron") || !state["electron"].is_object())
    return record;
  const auto text = [&](const char* key) {
    const auto it = state["electron"].find(key);
    return it != state["electron"].end() && it->is_string() ? it->get<std::string>() : std::string();
  };
  record.result = text("result");
  const fs::path folder = fromUtf8(text("started"));
  if (!folder.empty() && options_.system->samePath(folder, oldFolder())) {
    Started started{fromUtf8(text("uninstaller")), fromUtf8(text("backup"))};
    if (started.uninstaller.filename() != kTemporaryName ||
        !toUtf8(started.uninstaller.parent_path().filename()).starts_with(kTemporaryPrefix))
      started.uninstaller.clear();
    if (!options_.system->samePath(started.backup.parent_path(), options_.userData / "backups"))
      started.backup.clear();
    record.started = std::move(started);
  }
  return record;
}

void ElectronMigration::write(const std::string& key, const std::string& value, const fs::path& backup,
                              const fs::path& uninstaller)
{
  nlohmann::json state = {{"electron", {{key, value}, {"at", stamp(options_.now())}}}};
  if (!backup.empty())
    state["electron"]["backup"] = toUtf8(backup);
  if (!uninstaller.empty())
    state["electron"]["uninstaller"] = toUtf8(uninstaller);
  // Written next to the settings but never into them: settings.json keeps
  // the format the Electron app reads, in case the user goes back.
  fs::path temporary = stateFile_;
  temporary += ".tmp";
  std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
  out << state.dump(2, ' ', false, nlohmann::json::error_handler_t::replace) << '\n';
  out.close();
  std::error_code error;
  if (out) {
    options_.system->flush(temporary);
    fs::rename(temporary, stateFile_, error);
  }
  // Not fatal: without the record the next start looks again, and after an
  // interrupted removal only misses the old shortcuts and login entries.
  if (!out || error)
    log("warn", "Could not write " + toUtf8(stateFile_));
}

bool ElectronMigration::done() const
{
  const Record record = read();
  return record.result == "kept" || (!record.result.empty() && !options_.system->uninstallEntry());
}

// Whether the uninstaller did its work. It deletes the files in the order of
// their names, itself near the end, and then its registry entry.
bool ElectronMigration::removed() const
{
  return !isFile(oldUninstaller()) || (!options_.system->uninstallEntry() && !isFile(oldFolder() / "Shard.exe"));
}

bool ElectronMigration::uninstallerEnded(const Started& started, std::chrono::milliseconds limit)
{
  MigrationSystem& system = *options_.system;
  if (uninstaller_) {
    const auto code = uninstaller_->wait(limit);
    if (!code)
      return false;
    uninstaller_.reset();
    log(*code == 0 ? "info" : "warn", "The Electron uninstaller ended with " + std::to_string(*code));
  } else if (!started.uninstaller.empty()) {
    // Started by an earlier run of this program, so there is nothing but its
    // name to wait for.
    for (auto waited = std::chrono::milliseconds(0); !system.processesInside(started.uninstaller.parent_path()).empty();
         waited += kPoll) {
      if (waited >= limit)
        return false;
      system.sleep(kPoll);
    }
  }
  if (!started.uninstaller.empty())
    removeTemporary(started.uninstaller);
  return true;
}

// A copy of the files in kBackedUp, or the previous one when nothing has
// changed since: the library can be large.
fs::path ElectronMigration::backUp(const std::string& when, const fs::path& previous)
{
  std::vector<std::string> names;
  bool changed = previous.empty();
  for (const char* name : kBackedUp) {
    const bool present = isFile(options_.userData / name);
    if (present)
      names.push_back(name);
    if (!changed && (present || isFile(previous / name)))
      changed = !sameFile(options_.userData / name, previous / name);
  }
  if (!changed)
    return previous;
  if (names.empty())
    return {};
  const fs::path base = options_.userData / "backups" / ("electron-" + when);
  fs::path backup = base;
  std::error_code error;
  for (int number = 2; fs::exists(backup, error); ++number)
    backup = fs::path(base) += "-" + std::to_string(number);
  fs::create_directories(backup);
  // SQLite's -wal and -shm belong to library.db. The old app is closed, and
  // the native app opens the library only after this, so plain copies match.
  for (const std::string& name : names) {
    copyWithTime(options_.userData / name, backup / name);
    options_.system->flush(backup / name);
  }
  return backup;
}

// The uninstaller keeps app data unless told otherwise; make sure.
bool ElectronMigration::restore(const fs::path& backup)
{
  bool any = false;
  for (const std::string name : kBackedUp) {
    std::error_code error;
    if (backup.empty() || !isFile(backup / name) || fs::exists(options_.userData / name, error))
      continue;
    // SQLite would apply an old -wal to a library that was written since.
    if (name.starts_with("library.db-") && !sameFile(options_.userData / "library.db", backup / "library.db"))
      continue;
    try {
      copyWithTime(backup / name, options_.userData / name);
      log("warn", "Restored " + name + ", which was deleted during the removal of the old app");
      any = true;
    } catch (const std::exception& failure) {
      log("error", "Could not restore " + name + " from " + toUtf8(backup) + ": " + failure.what());
    }
  }
  return any;
}

MigrationResult ElectronMigration::run()
{
  try {
    return move();
  } catch (const std::exception& error) {
    log("error", std::string("The move stopped: ") + error.what());
    MigrationResult result;
    result.status = MigrationResult::Status::Failed;
    result.message = kStillInstalled;
    return result;
  }
}

MigrationResult ElectronMigration::move()
{
  using Status = MigrationResult::Status;
  MigrationSystem& system = *options_.system;
  const Record record = read();
  if (record.result == "kept")
    return {};

  const auto answer = [](Status status, std::string message, const fs::path& backup = {}) {
    return MigrationResult{status, std::move(message), backup};
  };
  const auto stillRemoving = [&](const fs::path& backup) {
    log("warn", "The Electron uninstaller is still running");
    return answer(Status::StillRemoving,
                  "The old Shard app is still being removed. Wait a moment, then try again.", backup);
  };
  // Never stop the old app: the user closes it.
  const auto oldAppRunning = [&](const fs::path& program, const fs::path& backup) {
    log("warn", "The Electron app is running: " + toUtf8(program));
    return answer(Status::OldAppRunning, "Close the old Shard app to finish moving to the new one.", backup);
  };

  fs::path backup;
  bool restored = false;
  if (record.started) {
    log("info", "Continuing a move that was not finished");
    step(MigrationStep::Uninstall);
    backup = record.started->backup;
    if (!uninstallerEnded(*record.started, options_.uninstallLimit))
      return stillRemoving(backup);
    restored = restore(backup);
  }

  const auto entry = system.uninstallEntry();
  if (entry) {
    const fs::path program = commandProgram(entry->uninstallString);
    const fs::path folder = entry->installLocation.empty() ? program.parent_path() : entry->installLocation;
    if (!system.samePath(program, oldUninstaller()) || !system.samePath(folder, oldFolder())) {
      log("warn", "The Electron app is installed elsewhere: " + entry->uninstallString + " in " + toUtf8(folder));
      return answer(Status::NotRemovable,
                    "The old Shard app is still installed" + (folder.empty() ? "" : " in " + toUtf8(folder)) +
                        ", and Shard cannot remove it from there. Uninstall it in Windows Settings under Apps. Your clips "
                        "and settings stay.");
    }
  }
  if (record.started && removed())
    return finish(backup, restored);
  if (!entry && !record.started) {
    if (!record.result.empty())
      return {};
    log("info", "No Electron install of Shard to move");
    write("result", "none", {});
    return answer(Status::NotInstalled, {});
  }
  if (!isFile(oldUninstaller())) {
    log("warn", "The uninstaller of the Electron app is missing: " + toUtf8(oldUninstaller()));
    return answer(Status::NotRemovable,
                  "Windows still lists the old Shard app, but its uninstaller is missing from " + toUtf8(oldFolder()) +
                      ". Remove it from the list in Windows Settings under Apps, then delete that folder. Your clips and "
                      "settings stay.");
  }
  log("info", "Moving the Electron app (entry says " + (entry ? entry->displayVersion : "nothing") + ") in " +
                  toUtf8(oldFolder()));

  step(MigrationStep::CloseOldApp);
  for (auto waited = std::chrono::milliseconds(0);; waited += kPoll) {
    const auto running = system.processesInside(oldFolder());
    if (running.empty())
      break;
    if (waited >= options_.waitForOldApp)
      return oldAppRunning(running.front(), backup);
    system.sleep(kPoll);
  }

  step(MigrationStep::BackUp);
  const std::string when = stamp(options_.now());
  try {
    const fs::path previous = backup;
    backup = backUp(when, previous);
    if (!backup.empty())
      log("info", (backup == previous ? "Nothing changed since the backup in " : "Backed up settings, games and library to ") +
                      toUtf8(backup));
  } catch (const std::exception& error) {
    log("error", std::string("Backup failed, leaving the Electron app installed: ") + error.what());
    return answer(Status::Failed,
                  "The old Shard app is still installed: your settings could not be backed up before removing it.");
  }

  step(MigrationStep::Uninstall);
  std::random_device random;
  std::error_code error;
  fs::path temporary = fs::temp_directory_path(error) / (kTemporaryPrefix + when + "-" + std::to_string(random()));
  if (!error)
    fs::create_directories(temporary, error);
  // Long names, as Windows reports the images of processes.
  if (!error)
    temporary = fs::canonical(temporary, error);
  const Started started{temporary / kTemporaryName, backup};
  if (!error)
    fs::copy_file(oldUninstaller(), started.uninstaller, error);
  if (error) {
    log("error", "Cannot copy the Electron uninstaller: " + error.message());
    removeTemporary(started.uninstaller);
    return answer(Status::Failed, kStillInstalled, backup);
  }
  write("started", toUtf8(oldFolder()), backup, started.uninstaller);

  // Directly before the uninstaller, which does not look any more and would
  // delete the files of a running app.
  if (const auto running = system.processesInside(oldFolder()); !running.empty()) {
    removeTemporary(started.uninstaller);
    return oldAppRunning(running.front(), backup);
  }
  // The NSIS uninstaller copies itself away and returns at once unless it
  // runs as a copy with _?= naming the install folder; then it works in place
  // and its exit is the end of the uninstallation. --keep-shortcuts keeps
  // Shard.lnk, which now belongs to (or is turned into one for) the new app.
  log("info", "Running the Electron uninstaller");
  uninstaller_ = system.start(started.uninstaller, {"/S", "/currentuser", "--keep-shortcuts", "_?=" + toUtf8(oldFolder())});
  if (!uninstaller_) {
    log("error", "The Electron uninstaller could not be started");
    removeTemporary(started.uninstaller);
    return answer(Status::Failed, kStillInstalled, backup);
  }
  running_ = started;
  if (!uninstallerEnded(started, options_.uninstallLimit))
    return stillRemoving(backup);
  restored = restore(backup) || restored;
  if (!removed())
    return answer(Status::Failed,
                  std::string(kStillInstalled) +
                      (restored ? " Its uninstaller deleted some of your data; it was restored." : ""),
                  backup);
  return finish(backup, restored);
}

// Everything after the files are gone. Repeats safely when it was interrupted.
MigrationResult ElectronMigration::finish(const fs::path& backup, bool restored)
{
  MigrationSystem& system = *options_.system;
  std::error_code error;
  step(MigrationStep::Finish);
  system.removeUninstallEntry();

  for (const fs::path& link : system.shortcuts()) {
    const auto target = system.shortcutTarget(link);
    if (target && system.isInside(*target, oldFolder())) {
      const bool changed = system.retargetShortcut(link, options_.newExecutable);
      log(changed ? "info" : "warn", (changed ? "Pointed " : "Could not point ") + toUtf8(link) + " at the new app");
    }
  }

  // What the old app downloaded and calculated, up to 1.1 GB; its uninstaller
  // leaves it: electron-updater's downloads and the editor's sound and pictures.
  for (const fs::path& cache : {system.localAppData() / "shard-updater", system.tempFolder() / "shard-editor-audio",
                                system.tempFolder() / "shard-editor-frames"})
    if (fs::is_directory(fs::symlink_status(cache, error)) && fs::remove_all(cache, error) > 0 && !error)
      log("info", "Removed " + toUtf8(cache));

  if (startWithWindows(options_.userData / "settings.json")) {
    if (system.retargetLoginItems(oldFolder(), options_.newExecutable) == 0)
      system.addLoginItem(options_.newExecutable);
    log("info", "Start with Windows now starts the new app");
  } else if (const int removedItems = system.removeLoginItems(oldFolder()); removedItems > 0) {
    log("info", "Removed " + std::to_string(removedItems) + " Start with Windows entries of the old app");
  }
  if (const int layers = system.removeVulkanLayers(oldFolder()); layers > 0)
    log("info", "Removed " + std::to_string(layers) + " Vulkan layer entries of the old app");

  write("result", "moved", backup);
  MigrationResult result;
  result.status = MigrationResult::Status::Moved;
  result.backup = backup;
  result.message = "Welcome to the new Shard. Your clips, settings, games and themes stayed where they were.";
  if (!backup.empty())
    result.message += " A copy of your settings and library is in " + toUtf8(backup) + ".";
  if (restored)
    result.message += " The old app's uninstaller deleted some of your data; it was restored from that copy.";
  if (fs::is_directory(oldFolder(), error) && !fs::is_empty(oldFolder(), error)) {
    log("warn", "Files of the old app are left in " + toUtf8(oldFolder()));
    result.message += " Some files of the old app could not be deleted; you can delete " + toUtf8(oldFolder()) + ".";
  }
  log("info", "Moved to the native app");
  return result;
}

void forgetKeptOldApp(const fs::path& userData)
{
  const fs::path file = userData / "migration.json";
  std::ifstream in(file, std::ios::binary);
  const nlohmann::json state = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
  in.close();
  std::error_code error;
  if (state == nlohmann::json() || state.is_discarded())
    return;
  if (const auto electron = state.find("electron"); electron != state.end() && electron->is_object() && electron->value("result", nlohmann::json()) == "kept")
    fs::remove(file, error);
}

void ElectronMigration::keepOldApp()
{
  const Record record = read();
  if (record.started && !uninstallerEnded(*record.started, std::chrono::milliseconds(0))) {
    log("warn", "The Electron app cannot be kept: its uninstaller is running");
    return;
  }
  log("info", "The user keeps the Electron app installed");
  write("result", "kept", {});
}

} // namespace shard::update

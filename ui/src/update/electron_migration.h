#pragma once

// Moving an Electron install (0.1.x, NSIS) over to the native app, on the
// native app's first starts and again if the user went back to the old app in
// between. docs/MOVING.md explains why each step is there. Of the user data,
// only files that the old uninstaller deleted are written, from the backup.
//
// Only an installed native app does this; a portable copy or a build that was
// not installed from a package never touches the Electron install.

#include "running_program.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::update {

// The old app's uninstall entry: HKCU\...\Uninstall\<appId GUID>.
struct ElectronUninstallEntry {
  std::string uninstallString; // UTF-8, as written by the NSIS installer
  std::string displayVersion;  // not updated by in-app updates, so only for the log
  // The folder the uninstaller deletes. It takes this from its own registry
  // key, whatever folder its command line names.
  std::filesystem::path installLocation;
};

// What the migration needs from the operating system. Tests replace it.
class MigrationSystem {
public:
  virtual ~MigrationSystem() = default;

  virtual std::optional<ElectronUninstallEntry> uninstallEntry() = 0;
  // Both registry keys of the old app. Called only after its files are gone;
  // does nothing when the keys are gone too.
  virtual void removeUninstallEntry() = 0;
  virtual std::filesystem::path localAppData() = 0;
  virtual std::filesystem::path tempFolder() = 0;
  // Whether two paths name the same file, and whether a file lies inside a
  // folder, by the rules of this file system (case-insensitive on Windows).
  virtual bool samePath(const std::filesystem::path& a, const std::filesystem::path& b) = 0;
  virtual bool isInside(const std::filesystem::path& file, const std::filesystem::path& folder) = 0;

  // Images of running processes inside the folder. Throws when Windows does
  // not list them: "none" would let the files of a running app be deleted.
  virtual std::vector<std::filesystem::path> processesInside(const std::filesystem::path& folder) = 0;
  // Null when it could not be started.
  virtual std::unique_ptr<RunningProgram> start(const std::filesystem::path& program,
                                                const std::vector<std::string>& arguments) = 0;

  // "Start with Windows" entries that start a program inside `folder`: point
  // them at `executable`, keeping their name and whether the user switched
  // them off, or remove them. Returns how many there were.
  virtual int retargetLoginItems(const std::filesystem::path& folder, const std::filesystem::path& executable) = 0;
  virtual int removeLoginItems(const std::filesystem::path& folder) = 0;
  virtual void addLoginItem(const std::filesystem::path& executable) = 0;

  // Vulkan implicit layer entries whose manifest lies inside the folder.
  virtual int removeVulkanLayers(const std::filesystem::path& folder) = 0;

  // The places where the old installer put Shard.lnk and the user may have
  // pinned it; files that do not exist are left out.
  virtual std::vector<std::filesystem::path> shortcuts() = 0;
  virtual std::optional<std::filesystem::path> shortcutTarget(const std::filesystem::path& link) = 0;
  virtual bool retargetShortcut(const std::filesystem::path& link, const std::filesystem::path& target) = 0;

  // Has the content of a written file stored before anything that follows, so
  // that a power loss cannot lose it.
  virtual void flush(const std::filesystem::path& file) = 0;
  virtual void sleep(std::chrono::milliseconds duration) = 0;
};

struct MigrationResult {
  enum class Status {
    AlreadyDone,   // nothing happened
    NotInstalled,  // no Electron install; recorded
    Moved,         // the old app was removed; show the welcome line once
    OldAppRunning, // offer "Try again"
    Failed,        // the old app is still installed: offer "Remove it" (run() again) and "Keep it"
    // Its uninstaller has not finished: offer "Try again", which waits for the
    // same one, but not "Keep it". Shard can be used meanwhile.
    StillRemoving,
    // It is in another folder or without its uninstaller, so only the user can
    // remove it: show the message and offer "Keep it", which also ends the
    // reminder at every start.
    NotRemovable,
  };
  Status status = Status::AlreadyDone;
  std::string message; // for the user; empty for AlreadyDone and NotInstalled
  std::filesystem::path backup;
};

// What run() is doing, for showing it. A step can be left out or come again.
enum class MigrationStep { CloseOldApp, BackUp, Uninstall, Finish };

struct MigrationOptions {
  std::filesystem::path userData;      // %APPDATA%\Shard
  std::filesystem::path newExecutable; // the installed shard.exe
  std::shared_ptr<MigrationSystem> system;
  std::function<void(const std::string& severity, const std::string& message)> log;
  std::chrono::milliseconds waitForOldApp = std::chrono::seconds(30);
  std::chrono::milliseconds uninstallLimit = std::chrono::minutes(5); // for waiting; the uninstaller goes on
  std::function<std::chrono::system_clock::time_point()> now = [] { return std::chrono::system_clock::now(); };
};

class ElectronMigration {
public:
  explicit ElectronMigration(MigrationOptions options);

  // Called on the thread of run().
  void onStep(std::function<void(MigrationStep)> handler) { step_ = std::move(handler); }
  // Blocks for up to a few minutes: call it on a worker thread, before the
  // services exist. They open the library, which the backup copies as files,
  // and start capturing, which the old app may still be doing. Safe to call
  // again after any result, also in a later start after this process or
  // Windows ended in the middle.
  MigrationResult run();
  // "Keep it": both apps stay installed and the question is not asked again.
  // Ignored while the uninstaller runs.
  void keepOldApp();
  // Whether run() has nothing to do. Cheap enough for every start.
  bool done() const;

private:
  // A removal that migration.json says was started but not finished. The old
  // app's registry entry cannot tell: its uninstaller deletes that itself.
  struct Started {
    std::filesystem::path uninstaller; // the temporary copy that runs
    std::filesystem::path backup;
  };
  struct Record {
    std::string result; // "none", "moved", "kept" or empty
    std::optional<Started> started;
  };

  std::filesystem::path oldFolder() const;
  std::filesystem::path oldUninstaller() const;
  Record read() const;
  void write(const std::string& key, const std::string& value, const std::filesystem::path& backup,
             const std::filesystem::path& uninstaller = {});
  bool removed() const;
  // False while the uninstaller still runs after `limit`.
  bool uninstallerEnded(const Started& started, std::chrono::milliseconds limit);
  std::filesystem::path backUp(const std::string& stamp, const std::filesystem::path& previous);
  bool restore(const std::filesystem::path& backup);
  MigrationResult move();
  MigrationResult finish(const std::filesystem::path& backup, bool restored);
  void log(const std::string& severity, const std::string& message) const;
  void step(MigrationStep now) const
  {
    if (step_)
      step_(now);
  }

  MigrationOptions options_;
  std::function<void(MigrationStep)> step_;
  std::filesystem::path stateFile_;
  std::unique_ptr<RunningProgram> uninstaller_; // set until it has ended
  Started running_;                             // what it belongs to
};

// For the uninstaller: the answer "Keep it" belongs to this installation. The
// next one asks again.
void forgetKeptOldApp(const std::filesystem::path& userData);

// The migration for this executable, or nothing when it is not an installed
// native app (portable copies and development builds never migrate).
std::unique_ptr<ElectronMigration> openElectronMigration(
    const std::filesystem::path& userData,
    std::function<void(const std::string& severity, const std::string& message)> log);

} // namespace shard::update

// The move from the Electron app against a fake system: a temporary user data
// folder, a temporary "installed" Electron app and an uninstaller that is a
// function. No registry, process or shortcut of this computer is involved.
#include "update/electron_migration.h"
#include "update_tests.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <stdexcept>

using namespace shard::update;
using shardtest::readFile;
using shardtest::TempDir;
using shardtest::writeFile;
namespace fs = std::filesystem;
using Status = MigrationResult::Status;

namespace {

// Thrown by the fake uninstaller where the computer loses its power. Not a
// std::exception, so nothing but the test catches it.
struct PowerLoss {};

struct FakeSystem : MigrationSystem {
  fs::path local;
  std::optional<ElectronUninstallEntry> entry;
  bool uninstallerRemovesEntry = true;
  int runningPolls = 0; // how many more times the old app is seen running
  bool startsLate = false; // the old app is opened while the library is copied
  int sleeps = 0;
  int hangs = 0;        // how many more waits for the uninstaller give up
  int strangerPolls = 0; // how long an uninstaller of an earlier start runs on
  bool cannotStart = false, noProcessList = false;
  std::vector<std::string> order;
  fs::path ranProgram;
  std::vector<std::string> ranArguments;
  std::function<int()> uninstaller;
  std::function<void()> whenStrangerEnds;
  std::function<fs::path()> whenStarted; // migration.json
  fs::path backups;
  std::map<std::string, fs::path> logins, links;
  std::vector<fs::path> vulkan;

  std::optional<ElectronUninstallEntry> uninstallEntry() override { return entry; }
  void removeUninstallEntry() override { entry.reset(); }
  fs::path localAppData() override { return local; }
  fs::path tempFolder() override { return local / "Temp"; }
  bool samePath(const fs::path& a, const fs::path& b) override { return a.lexically_normal() == b.lexically_normal(); }
  void flush(const fs::path& file) override { CHECK(fs::is_regular_file(file)); }
  bool isInside(const fs::path& file, const fs::path& folder) override
  {
    const fs::path relative = file.lexically_relative(folder);
    return !relative.empty() && *relative.begin() != "..";
  }
  std::vector<fs::path> processesInside(const fs::path& folder) override
  {
    if (noProcessList)
      throw std::runtime_error("no list");
    if (!samePath(folder, local / "Programs" / "Shard")) {
      if (strangerPolls <= 0)
        return {};
      if (--strangerPolls == 0 && whenStrangerEnds)
        whenStrangerEnds();
      return {folder / "Shard.exe"};
    }
    if (startsLate && fs::exists(backups))
      return {folder / "Shard.exe"};
    if (runningPolls <= 0)
      return {};
    --runningPolls;
    return {folder / "Shard.exe"};
  }
  struct FakeProgram : RunningProgram {
    FakeSystem* system;
    std::optional<int> wait(std::chrono::milliseconds) override
    {
      if (system->hangs > 0)
        return --system->hangs, std::nullopt;
      const int code = system->uninstaller();
      if (code == 0 && system->uninstallerRemovesEntry)
        system->entry.reset();
      return code;
    }
  };
  std::unique_ptr<RunningProgram> start(const fs::path& program, const std::vector<std::string>& arguments) override
  {
    order.push_back("uninstall");
    ranProgram = program;
    ranArguments = arguments;
    CHECK(fs::is_regular_file(program));
    // Written before it starts, or nothing would know of it afterwards.
    CHECK(whenStarted && readFile(whenStarted()).find("\"started\"") != std::string::npos);
    if (cannotStart)
      return nullptr;
    auto running = std::make_unique<FakeProgram>();
    running->system = this;
    return running;
  }
  int retargetLoginItems(const fs::path& folder, const fs::path& executable) override
  {
    int count = 0;
    for (auto& [name, target] : logins)
      if (isInside(target, folder))
        target = executable, ++count;
    return count;
  }
  int removeLoginItems(const fs::path& folder) override
  {
    return static_cast<int>(std::erase_if(logins, [&](const auto& item) { return isInside(item.second, folder); }));
  }
  void addLoginItem(const fs::path& executable) override { logins["added"] = executable; }
  int removeVulkanLayers(const fs::path& folder) override
  {
    return static_cast<int>(std::erase_if(vulkan, [&](const fs::path& p) { return isInside(p, folder); }));
  }
  std::vector<fs::path> shortcuts() override
  {
    std::vector<fs::path> names;
    for (const auto& [name, target] : links)
      names.emplace_back(name);
    return names;
  }
  std::optional<fs::path> shortcutTarget(const fs::path& link) override { return links.at(link.string()); }
  bool retargetShortcut(const fs::path& link, const fs::path& target) override
  {
    order.push_back("shortcut");
    links[link.string()] = target;
    return true;
  }
  void sleep(std::chrono::milliseconds) override { ++sleeps; }
};

struct World {
  TempDir dir{"shard-migration-test-"};
  fs::path data = dir.path / "Roaming" / "Shard";
  fs::path old = dir.path / "Local" / "Programs" / "Shard";
  fs::path fresh = dir.path / "Local" / "Shard" / "current" / "shard.exe";
  std::shared_ptr<FakeSystem> system = std::make_shared<FakeSystem>();
  std::vector<std::string> log;

  World()
  {
    for (const fs::path& folder : {data, old, fresh.parent_path()})
      fs::create_directories(folder);
    writeFile(data / "settings.json", R"({"app":{"startWithWindows":true},"future":{"kept":1}})");
    writeFile(data / "library.db", "library");
    writeFile(data / "library.db-wal", "pending writes");
    writeFile(data / "games.json", "{}");
    writeFile(data / "clip.mp4", "a clip");
    system->local = dir.path / "Local";
    system->backups = data / "backups";
    system->whenStarted = [this] { return data / "migration.json"; };
    install();
    system->uninstaller = [this] { return fs::remove_all(old), 0; };
  }

  // The old app, also after someone went back to it.
  void install()
  {
    fs::create_directories(old);
    writeFile(old / "Shard.exe", "old app");
    writeFile(old / "Uninstall Shard.exe", "uninstaller");
    system->entry =
        ElectronUninstallEntry{"\"" + (old / "Uninstall Shard.exe").string() + "\" /currentuser", "0.1.15", old};
  }

  ElectronMigration migration()
  {
    MigrationOptions options;
    options.userData = data;
    options.newExecutable = fresh;
    options.system = system;
    options.log = [this](const std::string&, const std::string& message) { log.push_back(message); };
    options.now = [] { return std::chrono::system_clock::time_point(std::chrono::seconds(1781000000)); };
    return ElectronMigration(options);
  }
  std::string recorded()
  {
    if (!fs::exists(data / "migration.json"))
      return "";
    const auto state = nlohmann::json::parse(readFile(data / "migration.json"), nullptr, false);
    return state.is_object() ? state["electron"].value("result", "") : "";
  }
  bool untouched() { return system->order.empty() && fs::exists(old / "Shard.exe") && !fs::exists(data / "backups"); }
  size_t backups()
  {
    return fs::exists(data / "backups")
               ? static_cast<size_t>(std::distance(fs::directory_iterator(data / "backups"), fs::directory_iterator()))
               : 0;
  }
};

void nothingToMove()
{
  World none;
  none.system->entry.reset();
  CHECK(none.migration().run().status == Status::NotInstalled);
  CHECK_EQ(none.recorded(), std::string("none"));
  CHECK(none.untouched());
  CHECK(none.migration().run().status == Status::AlreadyDone);

  CHECK(none.migration().done());

  // An entry that names any other program is never run. The user hears about
  // it at every start, until they removed the old app or chose to keep it.
  const auto refused = [](World& w, const std::string& folder) {
    for (int start = 0; start < 2; ++start) {
      const auto result = w.migration().run();
      CHECK(result.status == Status::NotRemovable);
      CHECK(result.message.find("Windows Settings") != std::string::npos);
      CHECK(result.message.find(folder) != std::string::npos);
      CHECK(w.system->order.empty());
      CHECK_EQ(w.recorded(), std::string());
      CHECK(!w.migration().done());
    }
  };
  for (const std::string command : {"\"C:\\Other\\Uninstall Shard.exe\" /S", "\"unfinished", "", "cmd.exe /c del"}) {
    World other;
    other.system->entry->uninstallString = command;
    other.system->entry->installLocation = "C:\\Other Place";
    refused(other, "C:\\Other Place");
    CHECK(other.untouched());
    other.system->entry->installLocation.clear();
    refused(other, command.starts_with("\"C:") ? "C:\\Other" : "");
  }
  World sibling;
  writeFile(sibling.old / "Other.exe", "x");
  sibling.system->entry->uninstallString = "\"" + (sibling.old / "Other.exe").string() + "\"";
  refused(sibling, sibling.old.string());
  CHECK(sibling.untouched());

  // The right uninstaller, which would delete another folder.
  World moved;
  moved.system->entry->installLocation = moved.dir.path / "Games";
  refused(moved, moved.system->entry->installLocation.string());
  CHECK(moved.untouched());
  moved.migration().keepOldApp();
  CHECK(moved.migration().run().status == Status::AlreadyDone);

  World gone; // the files were deleted by hand, the entry stayed
  fs::remove_all(gone.old);
  refused(gone, gone.old.string());
  gone.system->entry.reset();
  CHECK(gone.migration().run().status == Status::NotInstalled);

  World partly; // enough is left to remove the rest
  fs::remove(partly.old / "Shard.exe");
  CHECK(partly.migration().run().status == Status::Moved);
}

void moves()
{
  World w;
  const std::string settings = readFile(w.data / "settings.json");
  const fs::path desktop = w.dir.path / "Desktop.lnk", foreign = w.dir.path / "Pin.lnk";
  w.system->links = {{desktop.string(), w.old / "Shard.exe"}, {foreign.string(), w.dir.path / "Tool.exe"}};
  w.system->logins = {{"com.shard.app", w.old / "Shard.exe"}, {"Tool", w.dir.path / "Tool.exe"}};
  w.system->vulkan = {w.old / "resources" / "layer64.json", w.dir.path / "Local" / "Shard" / "current" / "layer64.json"};
  writeFile(w.system->local / "shard-updater" / "pending" / "old.exe", "x");
  writeFile(w.system->local / "Temp" / "shard-editor-audio" / "a.ogg", "x");
  writeFile(w.system->local / "Temp" / "shard-editor-frames" / "1" / "a.jpg", "x");
  writeFile(w.system->local / "Temp" / "shard-other" / "a.txt", "x");
  w.system->runningPolls = 3;

  const auto result = w.migration().run();
  CHECK(result.status == Status::Moved);
  CHECK_EQ(w.system->sleeps, 3);
  CHECK(w.system->order == (std::vector<std::string>{"uninstall", "shortcut"}));
  CHECK(w.system->ranArguments ==
        (std::vector<std::string>{"/S", "/currentuser", "--keep-shortcuts", "_?=" + w.old.string()}));
  CHECK_EQ(w.system->ranProgram.filename().string(), std::string("Shard.exe")); // makes it skip its search by name
  CHECK(!w.system->isInside(w.system->ranProgram, w.old)); // a copy, or Windows could not delete it
  CHECK(!fs::exists(w.system->ranProgram.parent_path()));

  CHECK(result.backup.parent_path() == w.data / "backups");
  for (const char* name : {"settings.json", "library.db", "library.db-wal", "games.json"})
    CHECK_EQ(readFile(result.backup / name), readFile(w.data / name));
  CHECK(!fs::exists(result.backup / "clip.mp4"));
  CHECK(result.message.find(result.backup.string()) != std::string::npos);
  CHECK_EQ(readFile(w.data / "settings.json"), settings);

  CHECK(w.system->links.at(desktop.string()) == w.fresh);
  CHECK(w.system->links.at(foreign.string()) == w.dir.path / "Tool.exe");
  CHECK(w.system->logins.at("com.shard.app") == w.fresh);
  CHECK(w.system->logins.at("Tool") == w.dir.path / "Tool.exe");
  CHECK_EQ(w.system->logins.size(), size_t(2));
  CHECK_EQ(w.system->vulkan.size(), size_t(1));
  CHECK(!fs::exists(w.system->local / "shard-updater"));
  CHECK(!fs::exists(w.system->local / "Temp" / "shard-editor-audio"));
  CHECK(!fs::exists(w.system->local / "Temp" / "shard-editor-frames"));
  CHECK(fs::exists(w.system->local / "Temp" / "shard-other" / "a.txt"));
  CHECK_EQ(w.recorded(), std::string("moved"));

  w.system->order.clear();
  CHECK(w.migration().done());
  CHECK(w.migration().run().status == Status::AlreadyDone);
  CHECK(w.system->order.empty());

  // Back to the old app for a while, then to this one again.
  w.install();
  writeFile(w.data / "library.db", "library with new clips");
  CHECK(!w.migration().done());
  const auto again = w.migration().run();
  CHECK(again.status == Status::Moved);
  CHECK(again.backup != result.backup);
  CHECK_EQ(readFile(again.backup / "library.db"), std::string("library with new clips"));
  CHECK_EQ(readFile(result.backup / "library.db"), std::string("library"));
  CHECK(!fs::exists(w.old));

  World later; // nothing was there at first
  later.system->entry.reset();
  CHECK(later.migration().run().status == Status::NotInstalled);
  later.install();
  CHECK(later.migration().run().status == Status::Moved);
}

void variations()
{
  {
    World w; // the setting is on, but Windows has no entry
    CHECK(w.migration().run().status == Status::Moved);
    CHECK(w.system->logins.at("added") == w.fresh);
  }
  for (const char* settings : {R"({"app":{"startWithWindows":false}})", "{broken", "[]", R"({"app":{"startWithWindows":"yes"}})"}) {
    World w;
    writeFile(w.data / "settings.json", settings);
    w.system->logins = {{"com.shard.app", w.old / "Shard.exe"}};
    CHECK(w.migration().run().status == Status::Moved);
    CHECK(w.system->logins.empty());
  }
  {
    World w; // the uninstaller removed its files but not its entry
    w.system->uninstallerRemovesEntry = false;
    CHECK(w.migration().run().status == Status::Moved);
    CHECK(!w.system->entry);
  }
  {
    World w; // it also removed user data
    w.system->uninstaller = [&] {
      fs::remove_all(w.old);
      fs::remove(w.data / "settings.json");
      fs::remove(w.data / "library.db");
      return 0;
    };
    const auto result = w.migration().run();
    CHECK(result.status == Status::Moved);
    CHECK_EQ(readFile(w.data / "library.db"), std::string("library"));
    CHECK(readFile(w.data / "settings.json").find("future") != std::string::npos);
    CHECK(result.message.find("restored") != std::string::npos);
  }
  {
    World w; // a file was locked
    w.system->uninstaller = [&] { return fs::remove(w.old / "Uninstall Shard.exe"), 0; };
    const auto result = w.migration().run();
    CHECK(result.status == Status::Moved);
    CHECK(result.message.find("you can delete " + w.old.string()) != std::string::npos);
  }
}

// The process or the computer ends at some point of the move.
void interruptions()
{
  const auto interrupted = [](World& w) {
    try {
      w.migration().run();
    } catch (const PowerLoss&) {
      return true;
    }
    return false;
  };
  const auto finishes = [](World& w, size_t uninstallers) {
    const fs::path link = w.dir.path / "Desktop.lnk";
    w.system->links = {{link.string(), w.old / "Shard.exe"}};
    const auto result = w.migration().run();
    CHECK(result.status == Status::Moved);
    CHECK_EQ(w.recorded(), std::string("moved"));
    CHECK(w.system->links.at(link.string()) == w.fresh);
    CHECK(w.system->logins.at("added") == w.fresh);
    CHECK_EQ(static_cast<size_t>(std::count(w.system->order.begin(), w.system->order.end(), "uninstall")), uninstallers);
    CHECK_EQ(w.backups(), size_t(1));
    CHECK_EQ(readFile(result.backup / "library.db"), std::string("library"));
    CHECK(!w.system->entry);
    CHECK(!fs::exists(w.old));
    CHECK(!fs::exists(w.system->ranProgram.parent_path()));
    CHECK(w.migration().run().status == Status::AlreadyDone);
  };
  {
    World w; // after the uninstaller was done and had removed its own entry
    w.system->uninstaller = [&]() -> int {
      fs::remove_all(w.old);
      w.system->entry.reset();
      throw PowerLoss();
    };
    CHECK(interrupted(w));
    CHECK(!w.migration().done());
    CHECK_EQ(w.recorded(), std::string());
    finishes(w, 1);
  }
  {
    World w; // between its files: the rest goes with a second run
    w.system->uninstaller = [&]() -> int {
      fs::remove(w.old / "Shard.exe");
      throw PowerLoss();
    };
    CHECK(interrupted(w));
    w.system->uninstaller = [&] { return fs::remove_all(w.old), 0; };
    finishes(w, 2);
  }
  {
    World w; // before its first file, and the library was deleted meanwhile
    w.system->uninstaller = []() -> int { throw PowerLoss(); };
    CHECK(interrupted(w));
    fs::remove(w.data / "library.db");
    fs::remove(w.data / "library.db-wal");
    w.system->uninstaller = [&] { return fs::remove_all(w.old), 0; };
    finishes(w, 2);
    CHECK_EQ(readFile(w.data / "library.db"), std::string("library"));
    CHECK_EQ(readFile(w.data / "library.db-wal"), std::string("pending writes"));
  }
  {
    World w; // the old app was used again before the second try
    w.system->uninstaller = [] { return 2; };
    CHECK(w.migration().run().status == Status::Failed);
    CHECK(w.migration().run().status == Status::Failed);
    CHECK_EQ(w.backups(), size_t(1)); // nothing had changed
    writeFile(w.data / "library.db", "library with new clips");
    fs::remove(w.data / "library.db-wal");
    w.system->uninstaller = [&] { return fs::remove_all(w.old), 0; };
    const auto result = w.migration().run();
    CHECK(result.status == Status::Moved);
    CHECK_EQ(w.backups(), size_t(2));
    CHECK_EQ(readFile(result.backup / "library.db"), std::string("library with new clips"));
    CHECK(!fs::exists(w.data / "library.db-wal")); // it belongs to the older library
  }
  {
    World w; // this process ended, the uninstaller did not
    w.system->uninstaller = []() -> int { throw PowerLoss(); };
    CHECK(interrupted(w));
    w.system->strangerPolls = 1000;
    CHECK(w.migration().run().status == Status::StillRemoving);
    w.migration().keepOldApp();
    CHECK_EQ(w.recorded(), std::string());
    w.system->sleeps = 0;
    w.system->strangerPolls = 4;
    w.system->whenStrangerEnds = [&] { fs::remove_all(w.old), w.system->entry.reset(); };
    finishes(w, 1);
    CHECK_EQ(w.system->sleeps, 4);
  }
  {
    World w; // removed in Windows Settings after a failure, then put elsewhere
    w.system->uninstaller = [] { return 2; };
    CHECK(w.migration().run().status == Status::Failed);
    fs::remove_all(w.old);
    w.system->entry->uninstallString = "\"D:\\Old Shard\\Uninstall Shard.exe\"";
    w.system->entry->installLocation = "D:\\Old Shard";
    CHECK(w.migration().run().status == Status::NotRemovable);
    CHECK(w.system->entry.has_value());
  }
  {
    // A record that was changed leads to no other folder.
    World w;
    const fs::path precious = w.dir.path / "Precious" / "Shard.exe";
    writeFile(precious, "x");
    writeFile(w.data / "migration.json",
              nlohmann::json{{"electron",
                              {{"started", w.old.string()},
                               {"backup", precious.parent_path().string()},
                               {"uninstaller", precious.string()}}}}
                  .dump());
    const auto result = w.migration().run();
    CHECK(result.status == Status::Moved);
    CHECK(result.backup.parent_path() == w.data / "backups");
    CHECK(fs::exists(precious));
    World other;
    other.system->entry.reset();
    writeFile(other.data / "migration.json", R"({"electron":{"started":"C:\\Other"}})");
    CHECK(other.migration().run().status == Status::NotInstalled);
    CHECK(fs::exists(other.old / "Shard.exe"));
  }
}

void failures()
{
  World w;
  w.system->runningPolls = 1000;
  auto result = w.migration().run();
  CHECK(result.status == Status::OldAppRunning);
  CHECK(!result.message.empty());
  CHECK_EQ(w.system->sleeps, 60); // half a minute
  CHECK(w.untouched());
  CHECK(!w.migration().done());
  w.system->runningPolls = 0;

  w.system->startsLate = true;
  CHECK(w.migration().run().status == Status::OldAppRunning);
  CHECK(w.system->order.empty());
  w.system->startsLate = false;
  w.system->noProcessList = true; // not the same as "nothing runs"
  CHECK(w.migration().run().status == Status::Failed);
  CHECK(w.system->order.empty());
  w.system->noProcessList = false;
  w.system->cannotStart = true;
  CHECK(w.migration().run().status == Status::Failed);
  w.system->cannotStart = false;

  // Failed, or said it worked and left the app in place.
  for (const int code : {2, 0}) {
    w.system->uninstallerRemovesEntry = false;
    w.system->uninstaller = [=] { return code; };
    w.system->logins = {{"com.shard.app", w.old / "Shard.exe"}};
    result = w.migration().run();
    CHECK(result.status == Status::Failed);
    CHECK(w.system->entry.has_value());
    CHECK(w.system->logins.at("com.shard.app") == w.old / "Shard.exe"); // the old app still works
    CHECK(!w.migration().done());
  }
  w.migration().keepOldApp();
  CHECK_EQ(w.recorded(), std::string("kept"));
  w.system->order.clear();
  CHECK(w.migration().run().status == Status::AlreadyDone);
  CHECK(w.system->order.empty());
  // Uninstalled and installed again: it asks again.
  forgetKeptOldApp(w.data);
  CHECK(!w.migration().done());
  forgetKeptOldApp(w.data); // nothing to forget

  World slow; // the retry waits for the same uninstaller
  slow.system->hangs = 2;
  auto migration = slow.migration();
  for (int i = 0; i < 2; ++i) {
    result = migration.run();
    CHECK(result.status == Status::StillRemoving);
    CHECK(result.message.find("still being removed") != std::string::npos);
    CHECK(fs::exists(slow.system->ranProgram));
  }
  slow.system->hangs = 1;
  migration.keepOldApp(); // too late for that
  CHECK_EQ(slow.recorded(), std::string());
  result = migration.run();
  CHECK(result.status == Status::Moved);
  CHECK_EQ(std::count(slow.system->order.begin(), slow.system->order.end(), "uninstall"), 1);
  CHECK(!fs::exists(slow.system->ranProgram.parent_path()));
  CHECK_EQ(slow.backups(), size_t(1));

  World unwritable; // the result cannot be recorded, which is no reason to stop
  fs::create_directories(unwritable.data / "migration.json");
  unwritable.system->whenStarted = [&] {
    const fs::path file = unwritable.dir.path / "unused";
    writeFile(file, "\"started\"");
    return file;
  };
  unwritable.system->hangs = 1; // and the retry still finds its uninstaller
  auto unrecorded = unwritable.migration();
  CHECK(unrecorded.run().status == Status::StillRemoving);
  CHECK(unrecorded.run().status == Status::Moved);
  CHECK_EQ(unwritable.system->order.size(), size_t(1));
  CHECK(unwritable.migration().run().status == Status::NotInstalled);

  World blocked; // without a backup nothing is removed
  writeFile(blocked.data / "backups", "a file where the folder has to be");
  CHECK(blocked.migration().run().status == Status::Failed);
  CHECK(blocked.system->order.empty());
  CHECK(fs::exists(blocked.old / "Shard.exe"));
}

} // namespace

void updatetest::runMigrationTests()
{
  nothingToMove();
  moves();
  variations();
  interruptions();
  failures();
}

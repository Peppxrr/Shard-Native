// What an uninstall deletes and, more important, what it does not. Uses text
// files as videos, in a temporary folder.
#include "fakes.h"
#include "tests.h"

#include "services/own_files.h"
#include "services/text.h"

#include "shard/contract/settings.h"
#include "shard/library/library.h"

#include <algorithm>

using namespace shard::ui::services;
using servicestest::fileExists;
using servicestest::writeFile;
namespace fs = std::filesystem;

namespace {

struct Files {
  shardtest::TempDir dir{"shard-own-\xC3\xA4-"}; // not only ASCII
  fs::path data = dir.path / "Roaming" / "Shard", chosen = dir.path / "Videos", earlier = dir.path / "Old drive",
           own = dir.path / "Desktop", medal = dir.path / "Medal";

  static void put(const fs::path& path) { writeFile(fromPath(path), "0123456789"); }

  void clip(shard::library::Library& library, const fs::path& path, const std::string& source = "clip", bool imported = false)
  {
    put(path);
    shard::contract::ClipRecord record;
    record.path = fromPath(path);
    record.source = source;
    record.sizeBytes = 10;
    if (imported) {
      record.importedFrom = "medal";
      library.addClip(record, shard::library::ImportSourceFingerprint{fromPath(medal / path.filename()), 10, 1});
    } else {
      library.addClip(record);
    }
  }

  Files()
  {
    auto settings = shard::contract::makeDefaultSettings();
    settings.storage.clipsDir = fromPath(chosen);
    settings.storage.limitGb = 77;
    settings.appearance.theme = "mine";
    writeFile(fromPath(data / "settings.json"), shard::contract::serializeSettings(settings));
    for (const char* name : {"games.json", "window.json", "Themes/mine/theme.css", "logs/shard.log", "Cache/old/0", "backup/settings.json"})
      put(data / name);
    shard::library::Library library(fromPath(data));
    clip(library, data / "clips" / "Game" / "one.mp4");
    clip(library, data / "unusual" / "two.mp4");
    clip(library, chosen / "clips" / "Game" / "three.mp4");
    clip(library, chosen / "recordings" / "four.mkv", "recording");
    clip(library, chosen / "editor" / "five.mp4", "edited");
    clip(library, chosen / "clips" / "six.mp4", "clip", true);
    clip(library, earlier / "clips" / "Game" / "seven.mp4"); // before another folder was chosen
    clip(library, own / "export.mp4", "edited");
    clip(library, medal / "eight.mp4", "clip", true);
    put(data / "thumbs" / "x.jpg");
    put(chosen / "holiday.mp4");
    put(chosen / "clips" / "Game" / "not in the library.mp4");
  }
  bool has(const fs::path& path) const { return fileExists(fromPath(path)); }
};

void found()
{
  const Files files;
  const OwnFiles own = findOwnFiles(fromPath(files.data));
  CHECK_EQ(own.videos, 7);
  CHECK_EQ(own.videoBytes, 70.0);
  CHECK_EQ(own.elsewhere, 2);
  CHECK_EQ(own.outside.size(), size_t{5});
  CHECK(own.folders == (std::vector<std::string>{fromPath(files.data), fromPath(files.chosen), fromPath(files.earlier)}));
  CHECK(!own.unreadable);
}

void keepsEverything()
{
  const Files files;
  CHECK(removeOwnFiles(fromPath(files.data), Keep::Everything).empty());
  CHECK(files.has(files.data / "Cache" / "old" / "0") && files.has(files.data / "settings.json"));
}

void keepsClips()
{
  const Files files;
  CHECK(removeOwnFiles(fromPath(files.data), Keep::Clips).empty());
  for (const fs::path& path : {files.data / "clips" / "Game" / "one.mp4", files.data / "unusual" / "two.mp4",
                               files.chosen / "clips" / "Game" / "three.mp4", files.chosen / "recordings" / "four.mkv",
                               files.earlier / "clips" / "Game" / "seven.mp4", files.own / "export.mp4",
                               files.data / "thumbs" / "x.jpg", files.data / "library.db"})
    CHECK(files.has(path));
  for (const char* name : {"games.json", "window.json", "Themes", "logs", "Cache", "backup"})
    CHECK(!fs::exists(files.data / name));
  CHECK_EQ(shard::library::Library(fromPath(files.data)).list().size(), size_t{9});
  // Only what belongs to the clips is left of the settings.
  const auto settings = shard::contract::loadSettingsText(shardtest::readFile(files.data / "settings.json"));
  CHECK_EQ(settings.storage.clipsDir, fromPath(files.chosen));
  CHECK_EQ(settings.storage.limitGb, 77);
  CHECK_EQ(settings.appearance.theme, shard::contract::makeDefaultSettings().appearance.theme);
}

void keepsNothing()
{
  const Files files;
  CHECK(removeOwnFiles(fromPath(files.data), Keep::Nothing).empty());
  CHECK(!fs::exists(files.data));
  CHECK(!fs::exists(files.chosen / "recordings") && !fs::exists(files.chosen / "editor"));
  CHECK(!files.has(files.chosen / "clips" / "Game" / "three.mp4") && !files.has(files.chosen / "clips" / "six.mp4"));
  CHECK(!fs::exists(files.earlier / "clips") && fs::exists(files.earlier));
  // The user's own.
  for (const fs::path& path : {files.chosen / "holiday.mp4", files.chosen / "clips" / "Game" / "not in the library.mp4",
                               files.own / "export.mp4", files.medal / "eight.mp4"})
    CHECK(files.has(path));
  CHECK(fs::exists(files.data.parent_path()));
}

void links()
{
  const Files files;
  std::error_code error;
  Files::put(files.dir.path / "Linked" / "kept.txt");
  fs::create_directory_symlink(files.dir.path / "Linked", files.data / "Themes" / "link", error);
#ifdef _WIN32
  // Windows wants a privilege for that, but not for a junction.
  const fs::path junction = files.data / "Themes" / "junction";
  CHECK_EQ(_wsystem((L"mklink /J \"" + junction.wstring() + L"\" \"" + (files.dir.path / "Linked").wstring() + L"\" >nul").c_str()), 0);
  CHECK(fs::exists(junction / "kept.txt"));
#else
  CHECK(!error);
#endif
  CHECK(removeOwnFiles(fromPath(files.data), Keep::Nothing).empty());
  CHECK(!fs::exists(files.data) && files.has(files.dir.path / "Linked" / "kept.txt"));
}

void otherFolders()
{
  const shardtest::TempDir dir;
  writeFile(fromPath(dir.path / "clips" / "a.mp4"), "x");
  CHECK(removeOwnFiles(fromPath(dir.path), Keep::Nothing).empty());
  CHECK(removeOwnFiles("", Keep::Nothing).empty());
  CHECK(fileExists(fromPath(dir.path / "clips" / "a.mp4")));
  CHECK_EQ(findOwnFiles(fromPath(dir.path)).videos, 0);
}

void damagedLibrary()
{
  const Files files;
  for (const char* name : {"library.db-wal", "library.db-shm"})
    fs::remove(files.data / name);
  writeFile(fromPath(files.data / "library.db"), std::string(8192, 'x'));
  CHECK(findOwnFiles(fromPath(files.data)).unreadable);
  // Which files are clips is unknown, so nothing goes.
  CHECK_EQ(removeOwnFiles(fromPath(files.data), Keep::Clips).size(), size_t{1});
  CHECK(files.has(files.data / "games.json") && files.has(files.data / "unusual" / "two.mp4"));
  CHECK(removeOwnFiles(fromPath(files.data), Keep::Nothing).empty());
  CHECK(!fs::exists(files.data) && files.has(files.chosen / "clips" / "Game" / "three.mp4"));
}

#ifdef _WIN32
void openFiles()
{
  const Files files;
  const fs::path busy = files.data / "logs" / "shard.log";
  FILE* file = _wfsopen(busy.c_str(), L"rb", 0x40 /* _SH_DENYNO: reading, but not deleting */);
  CHECK(file != nullptr);
  const auto left = removeOwnFiles(fromPath(files.data), Keep::Nothing);
  CHECK(left == std::vector<std::string>{fromPath(busy)});
  CHECK(!fs::exists(files.data / "clips") && !fs::exists(files.data / "settings.json"));
  if (file)
    std::fclose(file);
}
#endif

} // namespace

void servicestest::runOwnFilesTests()
{
  found();
  keepsEverything();
  keepsClips();
  keepsNothing();
  links();
  otherFolders();
  damagedLibrary();
#ifdef _WIN32
  openFiles();
#endif
}

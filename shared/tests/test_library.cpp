#include "test_util.h"

#include "shard/library/library.h"
#include "shard/library/library_import.h"
#include "shard/library/storage_watchdog.h"
#include "shard/policy/storage_policy.h"
#include "shard/settings/settings_store.h"
#include "shard/util/json.h"

#include <sqlite3.h>

#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>

using namespace shard::contract;
using namespace shard::library;
using namespace shard::policy;

namespace shardtest {

namespace fs = std::filesystem;

namespace {

double nowMs()
{
  return static_cast<double>(
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

StorageSettings limitBytesSettings(double bytes, bool autoCleanup = true, bool deleteEdited = false)
{
  StorageSettings s;
  s.limitGb = bytes / kGib;
  s.autoCleanup = autoCleanup;
  s.deleteEdited = deleteEdited;
  return s;
}

ClipRecord addClipWithFile(Library& library, const fs::path& root, const std::string& id, const std::string& source,
                           double createdAt, double importedAt, double sizeBytes, bool prot = false)
{
  const fs::path file = root / (id + ".mp4");
  writeFile(file, "video");
  ClipRecord rec;
  rec.id = id;
  rec.path = file.string();
  rec.thumb = "";
  rec.game = "Test Game";
  rec.createdAt = createdAt;
  rec.durationMs = 1000;
  rec.sizeBytes = sizeBytes;
  rec.width = 640;
  rec.height = 360;
  rec.fps = 60;
  rec.protectedClip = prot ? 1 : 0;
  rec.source = source;
  return library.addClip(rec, std::nullopt, std::nullopt, importedAt);
}

void testLibraryImport()
{
  TempDir temp("shard-import-");
  const fs::path source = temp.path / "Medal" / "Clips";
  const fs::path game = source / "American Truck Simulator";
  const fs::path file = game / "MedalTVAmericanTruckSimulator20260731034932782.mp4";
  writeFile(file, "video-content");
  writeFile(game / "ignore.txt", "ignore");

  const auto parsed = medalImportMetadata(source.string(), file.string(), 1);
  CHECK_EQ(parsed.game.value_or("<none>"), std::string("American Truck Simulator"));
  std::tm tm{};
  tm.tm_year = 2026 - 1900;
  tm.tm_mon = 6;
  tm.tm_mday = 31;
  tm.tm_hour = 3;
  tm.tm_min = 49;
  tm.tm_sec = 32;
  tm.tm_isdst = -1;
  const int64_t expected = static_cast<int64_t>(std::mktime(&tm)) * 1000 + 782;
  CHECK_EQ(parsed.createdAt, expected);
  CHECK_EQ(medalImportMetadata(game.string(), file.string(), 1).game.value_or("<none>"),
           std::string("American Truck Simulator"));
  const fs::path badDate = source / "MedalTVGame20260230010101000.mp4";
  CHECK_EQ(medalImportMetadata(source.string(), badDate.string(), 123).createdAt, int64_t(123));
  const fs::path plain = source / "id-render.mp4";
  CHECK(!medalImportMetadata(source.string(), plain.string(), 123).game.has_value());

  for (const char* name : {"", ".", "..", "../escape", "a/b", "a\\b", "NUL", "con.txt", "COM1", "bad.", "a:b"}) {
    CHECK_THROWS(validateClipBasename(std::string(name)));
  }
  CHECK_THROWS(validateClipBasename(std::string("a\0b", 3)));
  CHECK_EQ(validateClipBasename("Evening drive.mp4"), std::string("Evening drive"));
  CHECK_EQ(validateClipBasename("My Clip"), std::string("My Clip"));

  const auto scan = scanMp4Tree(source.string());
  CHECK_EQ(scan.errors.size(), size_t(0));
  CHECK_EQ(scan.files.size(), size_t(1));
  if (!scan.files.empty())
    CHECK_EQ(fs::path(scan.files[0]).filename().string(), file.filename().string());
  CHECK(scan.files.empty() || fs::path(scan.files[0]).is_absolute());

  const fs::path dest = temp.path / "copies";
  const std::string first = copyMp4ToUniquePath(file.string(), dest.string());
  const std::string second = copyMp4ToUniquePath(file.string(), dest.string());
  CHECK(first != second);
  CHECK_EQ(readFile(first), std::string("video-content"));
  CHECK_EQ(readFile(file), std::string("video-content"));
  CHECK_EQ(fs::path(first).filename().string(), file.filename().string());
  CHECK_EQ(fs::path(second).filename().string(),
           std::string("MedalTVAmericanTruckSimulator20260731034932782 (2).mp4"));
}

void testLibraryDataLayer()
{
  TempDir temp("shard-library-");
  const fs::path profile = temp.path / "profile";
  fs::create_directories(profile);
  const fs::path source = temp.path / "original.mp4";
  writeFile(source, "original-video");
  const fs::path managed = temp.path / "managed";

  {
    Library library(profile.string());
    ClipRecord rec;
    rec.path = (managed / "original.mp4").string();
    fs::create_directories(managed);
    writeFile(rec.path, "original-video");
    rec.thumb = "";
    rec.game = "VRChat";
    rec.createdAt = 123;
    rec.durationMs = 6000;
    rec.sizeBytes = 14;
    rec.source = "clip";
    const ImportSourceFingerprint fp = sourceFingerprint(source.string(), 14, 1000);
    const auto stored = library.addClip(rec, fp, std::nullopt, 500);
    const std::string id = stored.id;
    CHECK(!id.empty());
    CHECK_EQ(stored.createdAt, 123.0);
    CHECK(stored.importedFrom && *stored.importedFrom == "medal");

    const std::vector<uint8_t> blob(4816, 7);
    library.waveformPut(id, 1, "source-v1", blob);
    const auto got = library.waveformGet(id, 1, "source-v1");
    CHECK(got && *got == blob);
    CHECK(!library.waveformGet(id, 1, "source-v2").has_value()); // stale identity invalidates
    library.waveformPut(id, 1, "source-v2", blob);
    CHECK(library.waveformGet(id, 1, "source-v2").has_value());

    library.renameClip(id, "Drive");
    auto renamed = library.get(id);
    CHECK(renamed && fs::path(renamed->path).filename().string() == "Drive.mp4");
    CHECK_EQ(readFile(renamed->path), std::string("original-video"));
    library.renameClip(id, "drive");
    renamed = library.get(id);
    CHECK(renamed && fs::path(renamed->path).filename().string() == "drive.mp4");
    const fs::path occupied = managed / "occupied.mp4";
    writeFile(occupied, "other-video");
    CHECK_THROWS_MSG(library.renameClip(id, "occupied"), "already exists");
    CHECK_EQ(readFile(occupied), std::string("other-video"));
    const fs::path lockedPath = library.get(id)->path;
    auto unlock = library.tryLockPath(lockedPath.string());
    CHECK(unlock.has_value());
    CHECK_THROWS_MSG(library.renameClip(id, "locked"), "another operation");
    (*unlock)();
    library.close();
  }

  // Reopen: waveform survives restart; metadata intact.
  {
    Library library(profile.string());
    const auto clips = library.list();
    CHECK_EQ(clips.size(), size_t(1));
    if (!clips.empty()) {
      const std::string id = clips[0].id;
      const auto got = library.waveformGet(id, 1, "source-v2");
      CHECK(got && got->size() == 4816);
      CHECK(library.deleteClip(id));
      CHECK(!library.get(id).has_value());
      CHECK(!library.waveformGet(id, 1, "source-v2").has_value());
      // In-flight writes cannot resurrect a deleted waveform.
      library.waveformPut(id, 1, "source-v2", std::vector<uint8_t>(4, 1));
      CHECK(!library.waveformGet(id, 1, "source-v2").has_value());
    }

    // Reconcile: missing records are removed; busy paths survive; access
    // failures are not treated as deletions; untracked files stay.
    const fs::path dir = temp.path / "reconcile";
    fs::create_directories(dir);
    const fs::path clipFile = dir / "missing.mp4";
    writeFile(clipFile, "clip-video");
    ClipRecord rec;
    rec.path = clipFile.string();
    rec.createdAt = 1;
    rec.durationMs = 1;
    rec.sizeBytes = 4;
    rec.source = "clip";
    const std::string clipId = library.addClip(rec).id;
    auto release = library.tryLockPath(clipFile.string());
    fs::remove(clipFile);
    library.reconcile();
    CHECK(library.get(clipId).has_value()); // busy path survives
    (*release)();
    library.reconcile();
    CHECK(!library.get(clipId).has_value());

    const fs::path untracked = dir / "untracked.mp4";
    writeFile(untracked, "user-video");
    library.reconcile();
    CHECK_EQ(readFile(untracked), std::string("user-video"));
    CHECK_EQ(readFile(source), std::string("original-video"));
  }
}

void testLegacyDatabaseAndSettings()
{
  TempDir temp("shard-legacy-");
  const fs::path profile = temp.path / "legacy-profile";
  fs::create_directories(profile);
  const fs::path fixture =
      fs::path(SHARD_SHARED_SOURCE_DIR) / "tests" / "fixtures" / "library-0.1.17-legacy.db";
  fs::copy_file(fixture, profile / "library.db", fs::copy_options::overwrite_existing);

  const double before = nowMs();
  {
    Library library(profile.string());
    const auto clips = library.list();
    CHECK_EQ(clips.size(), size_t(3));
    // Newest first by created_at DESC.
    CHECK_EQ(clips[0].id, std::string("legacy-recording-1"));
    CHECK_EQ(clips[1].id, std::string("legacy-clip-2"));
    CHECK_EQ(clips[2].id, std::string("legacy-clip-1"));
    CHECK_EQ(clips[2].game.value_or(""), std::string("Elden Ring"));
    CHECK_EQ(clips[1].protectedClip, 1);
    CHECK_EQ(clips[0].source, std::string("recording"));
    CHECK_EQ(clips[2].width.value_or(0), 1920);
    CHECK_EQ(clips[2].sizeBytes, 12345.0);
    CHECK_EQ(clips[2].thumb, std::string("C:/Users/Legacy/AppData/Roaming/Shard/thumbs/1.jpg"));
    const auto snapshot = library.storageSnapshot();
    CHECK_EQ(snapshot.size(), size_t(3));
    for (const auto& clip : snapshot) {
      CHECK(clip.importedAt >= before - 5000 && clip.importedAt <= nowMs() + 1000);
    }
    // Fresh grace period on migration: legacy clips are not immediately deleted.
    StorageSettings settings = limitBytesSettings(900);
    CHECK(!library.deleteForStorage("legacy-clip-1", settings, nowMs(), true));
    CHECK_EQ(library.storageSnapshot().size(), size_t(3));
    // Data survives a reopen without re-migrating incorrectly.
    library.close();
    Library reopened(profile.string());
    CHECK_EQ(reopened.list().size(), size_t(3));
  }

  // Legacy zero limit meant "off"; must not become an active tiny target.
  const fs::path settingsProfile = temp.path / "settings-profile";
  writeFile(settingsProfile / "settings.json",
            R"({"storage":{"limitGb":0,"clipsDir":"","deleteEdited":false}})");
  shard::settings::SettingsStore store((settingsProfile / "settings.json").string());
  const Settings loaded = store.load();
  CHECK_EQ(loaded.storage.autoCleanup, false);
  CHECK_EQ(loaded.storage.limitGb, 20.0);
}

void testStorageCleanup()
{
  const double now = nowMs();
  const double day = kDayMs;
  const auto old = [&](double daysOld) { return now - daysOld * day; };

  // 1. Recordings and videos >= 25% of target are kept and do not count.
  {
    TempDir temp("shard-storage-large-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(2.0 * kGib);
    std::vector<ClipRecord> rows;
    rows.push_back(addClipWithFile(library, temp.path, "recording", "recording", old(40), now - 3 * day,
                                   std::floor(1.5 * kGib)));
    auto replay = addClipWithFile(library, temp.path, "oversized-replay", "clip", old(40), now - 3 * day,
                                  std::floor(0.6 * kGib));
    CHECK(!isAutoManagedClip(rows[0], settings));
    CHECK(!isAutoManagedClip(replay, settings));
    StorageSettings bigger = settings;
    bigger.limitGb = 20;
    CHECK(isAutoManagedClip(replay, bigger));
    for (int i = 0; i < 15; ++i)
      addClipWithFile(library, temp.path, "small-" + std::to_string(i), "clip", old(30 - i), now - 3 * day,
                      std::floor(0.09 * kGib));
    StorageWatchdog watchdog(library, [&] { return settings; });
    CHECK_EQ(watchdog.cleanUpNow(0), 0); // no review state: within target?
    // limit 2GiB: managed smalls = 15*0.09=1.35GiB < 2GiB -> nothing deleted
    CHECK_EQ(library.list().size(), size_t(17));
    const auto status = watchdog.status();
    CHECK(status.keptBytes >= rows[0].sizeBytes + replay.sizeBytes);
  }

  // 2. Target is literal: 95% full is not an instruction to shrink.
  {
    TempDir temp("shard-storage-near-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(2000);
    for (int i = 0; i < 20; ++i)
      addClipWithFile(library, temp.path, "near-" + std::to_string(i), "clip", old(100 - i), now - 3 * day, 95);
    StorageWatchdog watchdog(library, [&] { return settings; });
    CHECK_EQ(watchdog.check(), 0);
    CHECK_EQ(library.list().size(), size_t(20));
    CHECK_EQ(watchdog.status().reason, std::string("within-target"));
  }

  // 3. Routine growth removes exactly enough oldest clips, every time.
  {
    TempDir temp("shard-storage-routine-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(2000);
    std::vector<ClipRecord> rows;
    for (int i = 0; i < 20; ++i)
      rows.push_back(addClipWithFile(library, temp.path, "routine-" + std::to_string(i), "clip", old(100 - i),
                                     now - 3 * day, 100));
    StorageWatchdog watchdog(library, [&] { return settings; });
    for (int d = 0; d < 3; ++d) {
      std::vector<ClipRecord> arrivals;
      for (int i = 0; i < 4; ++i)
        arrivals.push_back(addClipWithFile(library, temp.path, "arrival-" + std::to_string(d) + "-" + std::to_string(i),
                                           "clip", nowMs(), nowMs(), 100));
      CHECK_EQ(watchdog.check(), 4);
      for (const auto& arrival : arrivals)
        CHECK(library.get(arrival.id).has_value());
      for (size_t i = 0; i < 4u * (d + 1); ++i)
        CHECK(!library.get(rows[i].id).has_value());
      for (size_t i = 4u * (d + 1); i < rows.size(); ++i)
        CHECK(library.get(rows[i].id).has_value());
      CHECK_EQ(watchdog.status().reason, std::string("within-target"));
    }
  }

  // 4. New arrivals keep 24h grace even with old capture timestamps.
  {
    TempDir temp("shard-storage-recent-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(900);
    std::vector<ClipRecord> rows;
    for (int i = 0; i < 10; ++i)
      rows.push_back(addClipWithFile(library, temp.path, "recent-" + std::to_string(i), "clip", now - 30 * day, now, 100));
    StorageWatchdog watchdog(library, [&] { return settings; });
    CHECK_EQ(watchdog.check(), 0);
    CHECK_EQ(watchdog.status().reason, std::string("recent"));
    for (const auto& row : rows)
      CHECK(library.get(row.id).has_value());
  }

  // 5. The five newest managed clips are never removed automatically.
  {
    TempDir temp("shard-storage-min-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(550);
    std::vector<ClipRecord> rows;
    for (int i = 0; i < 5; ++i)
      rows.push_back(addClipWithFile(library, temp.path, "minimum-" + std::to_string(i), "clip", old(100 - i),
                                     now - 3 * day, 120));
    StorageWatchdog watchdog(library, [&] { return settings; });
    CHECK_EQ(watchdog.check(), 0);
    CHECK_EQ(watchdog.status().reason, std::string("minimum"));
    for (const auto& row : rows)
      CHECK(library.get(row.id).has_value());
  }

  // 6. Large overage pauses until confirmed; confirmation is bounded.
  {
    TempDir temp("shard-storage-review-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(1000);
    std::vector<ClipRecord> rows;
    for (int i = 0; i < 30; ++i)
      rows.push_back(addClipWithFile(library, temp.path, "review-" + std::to_string(i), "clip", old(100 - i),
                                     now - 3 * day, 100));
    StorageWatchdog watchdog(library, [&] { return settings; });
    CHECK_EQ(watchdog.check(), 0);
    CHECK_EQ(watchdog.check(), 0);
    const auto status = watchdog.status();
    CHECK_EQ(status.reason, std::string("needs-review"));
    CHECK_EQ(status.reclaimCount, 20);
    CHECK_EQ(status.reclaimBytes, 2000.0);
    for (const auto& row : rows)
      CHECK(library.get(row.id).has_value());
    CHECK_EQ(watchdog.cleanUpNow(1999), 0);
    for (const auto& row : rows)
      CHECK(library.get(row.id).has_value());
    CHECK_EQ(watchdog.cleanUpNow(2000), 20);
    for (size_t i = 0; i < 20; ++i)
      CHECK(!library.get(rows[i].id).has_value());
    for (size_t i = 20; i < rows.size(); ++i)
      CHECK(library.get(rows[i].id).has_value());
    CHECK_EQ(watchdog.status().reason, std::string("within-target"));
  }

  // 7. Turning cleanup off keeps everything; draft preview uses supplied values.
  {
    TempDir temp("shard-storage-disabled-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(100, false);
    std::vector<ClipRecord> rows;
    for (int i = 0; i < 10; ++i)
      rows.push_back(addClipWithFile(library, temp.path, "disabled-" + std::to_string(i), "clip", old(100 - i),
                                     now - 3 * day, 100));
    StorageWatchdog watchdog(library, [&] { return settings; });
    CHECK_EQ(watchdog.check(), 0);
    CHECK_EQ(watchdog.cleanUpNow(1e15), 0);
    CHECK_EQ(watchdog.status().reason, std::string("disabled"));
    for (const auto& row : rows)
      CHECK(library.get(row.id).has_value());
    StorageSettings draft = settings;
    draft.autoCleanup = true;
    draft.limitGb = 950.0 / kGib;
    CHECK_EQ(watchdog.status(draft).reason, std::string("cleaning"));
  }

  // 8. Eligibility: favorites, edited clips (unless opted in), grace period.
  {
    TempDir temp("shard-storage-elig-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(1000, true, false);
    const auto favorite = addClipWithFile(library, temp.path, "favorite", "clip", old(300), now - 3 * day, 100, true);
    const auto edited = addClipWithFile(library, temp.path, "edited", "edited", old(300), now - 3 * day, 100);
    const auto fresh = addClipWithFile(library, temp.path, "fresh", "clip", old(300), now, 100);
    for (int i = 0; i < 10; ++i)
      addClipWithFile(library, temp.path, "peer-" + std::to_string(i), "clip", old(100 - i), now - 3 * day, 100);
    CHECK(!library.deleteForStorage(favorite.id, settings, nowMs(), true));
    CHECK(!library.deleteForStorage(edited.id, settings, nowMs(), true));
    CHECK(!library.deleteForStorage(fresh.id, settings, nowMs(), true));
    CHECK(library.get(favorite.id).has_value());
    CHECK(library.get(edited.id).has_value());
    CHECK(library.get(fresh.id).has_value());

    // Edited clips can be reclaimed once the user opts in.
    TempDir temp2("shard-storage-edited-");
    Library library2(temp2.path.string());
    StorageSettings optIn = limitBytesSettings(1000, true, true);
    const auto editedTarget =
        addClipWithFile(library2, temp2.path, "edited-opt-in-target", "edited", old(200), now - 3 * day, 100);
    for (int i = 0; i < 10; ++i)
      addClipWithFile(library2, temp2.path, "edited-peer-" + std::to_string(i), "clip", old(100 - i), now - 3 * day, 100);
    CHECK(library2.deleteForStorage(editedTarget.id, optIn, nowMs(), false));
    CHECK(!library2.get(editedTarget.id).has_value());
  }

  // 9. Locked oldest candidate stops the pass without substituting newer clips.
  {
    TempDir temp("shard-storage-locked-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(900);
    std::vector<ClipRecord> rows;
    for (int i = 0; i < 10; ++i)
      rows.push_back(addClipWithFile(library, temp.path, "locked-" + std::to_string(i), "clip", old(100 - i),
                                     now - 3 * day, 100));
    auto unlock = library.tryLockPath(rows[0].path);
    CHECK(unlock.has_value());
    StorageWatchdog watchdog(library, [&] { return settings; });
    CHECK_EQ(watchdog.check(), 0);
    CHECK(watchdog.lastPassBusy());
    for (const auto& row : rows)
      CHECK(library.get(row.id).has_value());
    (*unlock)();
    CHECK_EQ(watchdog.check(), 1);
    CHECK(!library.get(rows[0].id).has_value());
    CHECK(library.get(rows[1].id).has_value());
  }

  // 10. Favorites before unlink invalidate the plan.
  {
    TempDir temp("shard-storage-fav-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(900);
    std::vector<ClipRecord> rows;
    for (int i = 0; i < 10; ++i)
      rows.push_back(addClipWithFile(library, temp.path, "fav-" + std::to_string(i), "clip", old(100 - i),
                                     now - 3 * day, 100));
    library.setProtected(rows[0].id, true);
    CHECK(!library.deleteForStorage(rows[0].id, settings, nowMs(), false));
    CHECK(library.get(rows[0].id).has_value());
  }

  // 11. stop prevents later checks.
  {
    TempDir temp("shard-storage-stopped-");
    Library library(temp.path.string());
    StorageSettings settings = limitBytesSettings(100);
    for (int i = 0; i < 10; ++i)
      addClipWithFile(library, temp.path, "stopped-" + std::to_string(i), "clip", old(100 - i), now - 3 * day, 100);
    StorageWatchdog watchdog(library, [&] { return settings; });
    watchdog.stop();
    CHECK_EQ(watchdog.check(), 0);
    CHECK_EQ(library.list().size(), size_t(10));
  }
}

} // namespace

void runLibraryTests()
{
  testLibraryImport();
  testLibraryDataLayer();
  testLegacyDatabaseAndSettings();
  testStorageCleanup();
}

} // namespace shardtest

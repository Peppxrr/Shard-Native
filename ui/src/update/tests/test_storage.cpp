#include "update/sha256.h"
#include "update/update_feed.h"
#include "update/update_log.h"
#include "update/update_storage.h"
#include "update/version.h"
#include "update_tests.h"

#include <array>

using namespace shard::update;
namespace fs = std::filesystem;
using shardtest::readFile;
using shardtest::TempDir;
using shardtest::writeFile;

namespace {

void versions()
{
  CHECK(versionAtLeast("0.1.10", "0.1.9"));
  CHECK(!versionAtLeast("0.1.3", "0.1.4"));
  CHECK(versionAtLeast("0.2.0", "0.2.0"));
  CHECK(versionAtLeast("0.2.0", "0.2.0-test"));
  CHECK(!versionAtLeast("0.2.0-test", "0.2.0"));
  CHECK(!versionAtLeast("0.2.0-test.9", "0.2.0-test.10"));
  CHECK(!versionAtLeast("0.2.0-1", "0.2.0-a"));
  CHECK(!versionAtLeast("nonsense", "0.1.0"));
  CHECK(!versionAtLeast("0.2.0", ""));
  for (const char* bad : {"", "1", "1.2", "1.2.3.4", "01.2.3", "1.2.-3", "v1.2.3", "1.2.3-", "1.2.3-a..b", "1.2.3+build",
                          "1.2.3-01", "1.2.3 "})
    CHECK(!isValidVersion(bad));
  CHECK(isStableVersion("0.2.1"));
  CHECK(!isStableVersion("0.2.1-test"));
  CHECK(isValidVersion("0.2.1-test"));
}

void hashes()
{
  // FIPS 180-4 examples.
  const auto of = [](const std::string& text) {
    Sha256 hash;
    hash.update(text.data(), text.size());
    return hash.finish();
  };
  CHECK_EQ(of(""), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
  CHECK_EQ(of("abc"), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
  CHECK_EQ(of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
           std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
  Sha256 million;
  const std::string chunk(997, 'a'); // not a divisor of the block size
  for (int i = 0; i < 1003; ++i)
    million.update(chunk.data(), chunk.size());
  million.update(chunk.data(), 9);
  CHECK_EQ(million.finish(), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
}

void preferences()
{
  const TempDir dir("shard-update-");
  const fs::path file = dir.path / "data" / "updates.json";
  UpdatePreferencesFile first(file);
  CHECK(!first.value().scheduledVersion);
  first.update([](UpdatePreferences& p) {
    p.scheduledVersion = "0.2.1";
    p.dismissedVersion = "0.2.0";
    p.downloaded = DownloadedPackage{"0.2.1", "Shard-0.2.1-full.nupkg", std::string(64, 'a')};
  });
  const UpdatePreferences again = UpdatePreferencesFile(file).value();
  CHECK_EQ(again.scheduledVersion.value_or(""), std::string("0.2.1"));
  CHECK_EQ(again.dismissedVersion.value_or(""), std::string("0.2.0"));
  CHECK(!again.attemptedVersion);
  CHECK_EQ(again.downloaded ? again.downloaded->fileName : "", std::string("Shard-0.2.1-full.nupkg"));
  CHECK(!fs::exists(dir.path / "data" / "updates.json.tmp"));

  // A file of the Electron app, and damaged or hostile content.
  writeFile(file, R"({"scheduledVersion":"0.1.17","dismissedVersion":"1.2.3; rm","attemptedVersion":4,
    "downloaded":{"version":"0.2.1","fileName":"..\\..\\evil.nupkg","sha256":")" + std::string(64, 'a') + "\"}}");
  const UpdatePreferences old = UpdatePreferencesFile(file).value();
  CHECK_EQ(old.scheduledVersion.value_or(""), std::string("0.1.17"));
  CHECK(!old.dismissedVersion);
  CHECK(!old.attemptedVersion);
  CHECK(!old.downloaded);
  for (const char* text : {"", "{", "[]", "null", "\"x\""}) {
    writeFile(file, text);
    CHECK(!UpdatePreferencesFile(file).value().scheduledVersion);
  }

  // Not saved means not changed.
  writeFile(dir.path / "blocked", "a file where the folder should be");
  UpdatePreferencesFile blocked(dir.path / "blocked" / "updates.json");
  CHECK_THROWS(blocked.update([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; }));
  CHECK(!blocked.value().scheduledVersion);
}

void packages()
{
  for (const char* bad : {"", ".nupkg", "a.exe", "..\\a.nupkg", "../a.nupkg", "a/b.nupkg", "C:a.nupkg", "a..nupkg",
                          "a b.nupkg", ".a.nupkg", "a.nupkg:stream"})
    CHECK(!isPackageFileName(bad));
  CHECK(isPackageFileName("Shard-0.2.1-full.nupkg"));

  const TempDir dir("shard-update-");
  const fs::path root = dir.path / "packages";
  const PackageFolder folder(root);
  folder.removeLeftovers(); // a missing folder is no problem
  writeFile(root / "Shard-0.2.1-full.nupkg", "abc");
  DownloadedPackage package{"0.2.1", "Shard-0.2.1-full.nupkg",
                            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"};
  CHECK(folder.verify(package));
  writeFile(root / "Shard-0.2.1-full.nupkg", "abd");
  CHECK(!folder.verify(package));
  package.sha256.clear();
  package.fileName = "Shard-0.2.2-full.nupkg"; // missing file and missing hash are not "equal"
  CHECK(!folder.verify(package));

  writeFile(root / "Shard-0.2.1-full.partial", "half");
  writeFile(root / "Shard-0.2.1-delta.nupkg", "changes");
  writeFile(root / "RELEASES", "unrelated");
  folder.removeLeftovers();
  CHECK(!fs::exists(root / "Shard-0.2.1-full.partial"));
  CHECK(!fs::exists(root / "Shard-0.2.1-delta.nupkg"));
  CHECK(fs::exists(root / "Shard-0.2.1-full.nupkg"));
  CHECK(fs::exists(root / "RELEASES"));
  folder.remove("../outside.nupkg");
  folder.remove("Shard-0.2.1-full.nupkg");
  CHECK(!fs::exists(root / "Shard-0.2.1-full.nupkg"));
}

void feeds()
{
  const UpdateFeed release = releaseFeed();
  CHECK(!release.allowPrerelease);
  CHECK(release.folder.empty());
  CHECK_EQ(packageUrl(release, "0.2.1", "Shard-0.2.1-full.nupkg"),
           std::string("https://github.com/Peppxrr/Shard-Native/releases/download/v0.2.1/Shard-0.2.1-full.nupkg"));

  CHECK_EQ(developerFeedArgument({"--other", "--update-feed", "X"}).value_or(""), std::string("X"));
  CHECK_EQ(developerFeedArgument({"--update-feed=Y"}).value_or(""), std::string("Y"));
  CHECK(!developerFeedArgument({"--update-feeder", "--update-feed"}));

  CHECK(developerFeed("http://127.0.0.1:8080").has_value());
  CHECK_EQ(packageUrl(*developerFeed("http://localhost:8080/x"), "0.2.1", "a.nupkg"),
           std::string("http://localhost:8080/x/a.nupkg"));
  CHECK(developerFeed("http://[::1]:8080/").has_value());
  for (const char* bad : {"", "https://example.test/", "http://example.test/", "http://127.0.0.1.example.test/",
                          "http://127.0.0.1@example.test/", "http://localhost:80@example.test/", "ftp://127.0.0.1/",
                          "relative/folder", "\\\\server\\share", "//server/share", "file:///C:/"})
    CHECK(!developerFeed(bad));
  const TempDir dir("shard-update-");
  CHECK(developerFeed(dir.path.string()).has_value());
  CHECK(!developerFeed((dir.path / "missing").string()));
  // A drive letter or a link can stand for another computer.
  CHECK(!onNetwork(dir.path));
  CHECK(!developerFeed(dir.path.string(), [](const fs::path&) { return true; }));

  const PackageEntry good{"Shard", "0.2.1", "Shard-0.2.1-full.nupkg", std::string(64, 'a'), 1000};
  CHECK_EQ(packageProblem(good, "Shard"), std::string());
  const auto changed = [&](const std::function<void(PackageEntry&)>& change) {
    PackageEntry entry = good;
    change(entry);
    return !packageProblem(entry, "Shard").empty();
  };
  CHECK(changed([](PackageEntry& e) { e.packageId = "Other"; }));
  CHECK(changed([](PackageEntry& e) { e.version = "latest"; }));
  CHECK(changed([](PackageEntry& e) { e.fileName = "..\\..\\Shard.nupkg"; }));
  CHECK(changed([](PackageEntry& e) { e.fileName = "Shard.exe"; }));
  CHECK(changed([](PackageEntry& e) { e.sha256.clear(); }));
  CHECK(changed([](PackageEntry& e) { e.sha256.back() = 'g'; }));
  CHECK(changed([](PackageEntry& e) { e.size = 0; }));
  CHECK(changed([](PackageEntry& e) { e.size = uint64_t(1) << 40; }));
}

void logs()
{
  CHECK_EQ(withoutUrlSecrets("get https://u:p@host.test/a/b.exe?token=1#x failed; http://h.test ok"),
           std::string("get https://host.test/a/b.exe failed; http://h.test ok"));
  CHECK_EQ(withoutUrlSecrets("no address"), std::string("no address"));

  const TempDir dir("shard-update-");
  std::vector<shard::contract::DevConsoleLine> lines;
  UpdateLog log(dir.path / "logs", [&](const auto& line) { lines.push_back(line); });
  log.info("Checking https://host.test/x?secret");
  log.warn(std::string(9000, 'x'));
  const std::string text = readFile(dir.path / "logs" / "updates.log");
  CHECK(text.find("Z [info] Checking https://host.test/x\n") != std::string::npos);
  CHECK(text.size() < 8200);
  CHECK_EQ(lines.size(), size_t(2));
  CHECK_EQ(lines[0].level, std::string("updates"));
  writeFile(dir.path / "logs" / "updates.log", std::string(2 * 1024 * 1024 + 1, 'x'));
  log.error("after rotation");
  CHECK(fs::file_size(dir.path / "logs" / "updates.log") < 100);
  CHECK(fs::file_size(dir.path / "logs" / "updates.log.1") > 2 * 1024 * 1024);
}

} // namespace

void updatetest::runStorageTests()
{
  versions();
  hashes();
  preferences();
  packages();
  feeds();
  logs();
}

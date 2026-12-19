// The real update library against a made-up installation and a local folder as
// feed: what it offers, what it refuses and what is left on disk.
#include "fake_installation.h"

using namespace updatetest;
using namespace shard::update;
using shardtest::readFile;
using shardtest::writeFile;
namespace fs = std::filesystem;

namespace {

UpdateError::Code checkError(VelopackBackend& backend)
{
  try {
    backend.checkForUpdates();
  } catch (const UpdateError& error) {
    return error.code();
  }
  shardtest::reportFailure(__FILE__, __LINE__, "expected the check to fail");
  return UpdateError::Code::PackageDamaged;
}

void folderFeed()
{
  FakeInstallation app;
  const fs::path folder = app.dir.path / "feed";
  fs::create_directories(folder);
  UpdateFeed feed;
  feed.folder = folder;
  const auto backend = app.open(feed);
  CHECK_EQ(backend->currentVersion(), std::string("0.2.0"));
  CHECK_EQ(backend->appId(), std::string("ShardUnitTest"));
  const auto publish = [&](const std::vector<nlohmann::json>& entries) {
    writeFile(folder / "releases.win.json", feedText(entries));
  };
  CHECK_THROWS(backend->downloadUpdate({}));
  CHECK_THROWS(backend->startInstaller());

  publish({});
  CHECK(checkError(*backend) == UpdateError::Code::FeedMissing);
  writeFile(folder / "releases.win.json", "<html>not a feed</html>");
  CHECK(checkError(*backend) == UpdateError::Code::General);

  // Nothing older, equal or unfinished is offered.
  for (const char* version : {"0.1.9", "0.2.0", "0.2.0-test", "0.3.0-beta.1"}) {
    publish({feedEntry(version, packageBytes(version))});
    CHECK(!backend->checkForUpdates());
  }
  CHECK_THROWS(backend->downloadUpdate({}));

  // Entries that Velopack would use but Shard must not.
  const std::string bytes = packageBytes("0.2.1");
  const std::vector<std::pair<std::string, std::string>> hostile = {{"PackageId", "SomethingElse"},
                                                                    {"SHA256", ""},
                                                                    {"FileName", "..\\..\\evil.nupkg"},
                                                                    {"FileName", "evil.exe"}};
  for (const auto& [key, value] : hostile) {
    auto entry = feedEntry("0.2.1", bytes);
    entry[key] = value;
    publish({entry});
    CHECK(checkError(*backend) == UpdateError::Code::General);
    CHECK_THROWS(backend->downloadUpdate({}));
  }

  publish({feedEntry("0.2.0", packageBytes("0.2.0")), feedEntry("0.2.1", bytes), feedEntry("0.1.9", "old")});
  const auto release = backend->checkForUpdates();
  CHECK_EQ(release ? release->version : "", std::string("0.2.1"));
  CHECK_EQ(release ? release->notes : "", std::string("Notes of 0.2.1"));

  const fs::path package = app.location.packages / "ShardUnitTest-0.2.1-full.nupkg";
  const auto nothingLeft = [&] {
    for (const auto& file : fs::directory_iterator(app.location.packages))
      if (file.path().filename().string().find("ShardUnitTest") != std::string::npos)
        return false;
    return true;
  };
  // Not there, damaged with the right size, cut off, too long, empty.
  CHECK_THROWS(backend->downloadUpdate({}));
  std::string damaged = bytes;
  damaged[damaged.size() / 2] ^= 1;
  for (const std::string& content : {damaged, bytes.substr(0, bytes.size() / 2), bytes + "x", std::string()}) {
    writeFile(folder / "ShardUnitTest-0.2.1-full.nupkg", content);
    CHECK_THROWS(backend->downloadUpdate({}));
    CHECK(nothingLeft());
    CHECK(!backend->verifyDownloaded("0.2.1"));
  }
  CHECK(!app.preferences.value().downloaded);

  writeFile(folder / "ShardUnitTest-0.2.1-full.nupkg", bytes);
  backend->downloadUpdate({});
  CHECK(readFile(package) == bytes);
  CHECK(backend->verifyDownloaded("0.2.1"));
  CHECK(!backend->verifyDownloaded("0.2.0"));

  // A finished download is used again without the feed's file ...
  fs::remove(folder / "ShardUnitTest-0.2.1-full.nupkg");
  backend->downloadUpdate({});
  CHECK(backend->verifyDownloaded("0.2.1"));
  // ... unless it was changed, which the library itself would not notice.
  writeFile(package, damaged);
  CHECK(!backend->verifyDownloaded("0.2.1"));
  auto code = UpdateError::Code::General;
  try {
    backend->startInstaller();
  } catch (const UpdateError& error) {
    code = error.code();
  }
  CHECK(code == UpdateError::Code::PackageDamaged);
  CHECK(!fs::exists(package));
  writeFile(package, damaged);
  writeFile(folder / "ShardUnitTest-0.2.1-full.nupkg", bytes);
  backend->downloadUpdate({});
  CHECK(readFile(package) == bytes);

  // Opening the updater again clears what an interrupted download left.
  writeFile(app.location.packages / "ShardUnitTest-0.2.2-full.partial", "half");
  const auto again = app.open(feed);
  CHECK(!fs::exists(app.location.packages / "ShardUnitTest-0.2.2-full.partial"));
  CHECK(again->verifyDownloaded("0.2.1"));

  feed.allowPrerelease = true;
  publish({feedEntry("0.3.0-beta.1", bytes)});
  const auto beta = app.open(feed)->checkForUpdates();
  CHECK_EQ(beta ? beta->version : "", std::string("0.3.0-beta.1"));
}

void incompleteInstallation()
{
  FakeInstallation app;
  UpdateFeed feed;
  feed.folder = app.dir.path;
  fs::remove(app.location.manifest);
  CHECK_THROWS(app.open(feed));
  CHECK(!locateInstallation(currentExecutable()));
}

} // namespace

void updatetest::runVelopackTests()
{
  folderFeed();
  incompleteInstallation();
}

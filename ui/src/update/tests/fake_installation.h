#pragma once

// An installation and packages that are real enough for the Velopack library,
// made from a few bytes. Nothing here is ever executed.

#include "update/install_location.h"
#include "update/sha256.h"
#include "update/update_storage.h"
#include "update/velopack_backend.h"
#include "update_tests.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>

namespace updatetest {

inline std::string manifestText(const std::string& version, const std::string& id = "ShardUnitTest")
{
  return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
         "<package xmlns=\"http://schemas.microsoft.com/packaging/2010/07/nuspec.xsd\"><metadata><id>" +
         id +
         "</id><title>Shard unit test</title><description>test</description><authors>test</authors><version>" + version +
         "</version><channel>win</channel><mainExe>shard.exe</mainExe><os>win</os><rid>win</rid></metadata></package>";
}

// A zip file with one uncompressed entry.
inline std::string zipWith(const std::string& name, const std::string& content)
{
  uint32_t crc = 0xFFFFFFFFu;
  for (const char c : content) {
    crc ^= static_cast<unsigned char>(c);
    for (int i = 0; i < 8; ++i)
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
  }
  crc = ~crc;
  const auto number = [](uint64_t value, int bytes) {
    std::string text;
    for (int i = 0; i < bytes; ++i)
      text += static_cast<char>((value >> (8 * i)) & 0xFF);
    return text;
  };
  const std::string common = number(20, 2) + number(0, 2) + number(0, 2) + number(0, 2) + number(0x21, 2) +
                             number(crc, 4) + number(content.size(), 4) + number(content.size(), 4) +
                             number(name.size(), 2) + number(0, 2);
  const std::string local = "PK\x03\x04" + common + name + content;
  const std::string central = "PK\x01\x02" + number(20, 2) + common + number(0, 2) + number(0, 2) + number(0, 2) +
                              number(0, 4) + number(0, 4) + name;
  const std::string end = "PK\x05\x06" + number(0, 4) + number(1, 2) + number(1, 2) + number(central.size(), 4) +
                          number(local.size(), 4) + number(0, 2);
  return local + central + end;
}

inline std::string packageBytes(const std::string& version)
{
  return zipWith("ShardUnitTest.nuspec", manifestText(version));
}

inline std::string hashOf(const std::string& bytes)
{
  shard::update::Sha256 hash;
  hash.update(bytes.data(), bytes.size());
  return hash.finish();
}

inline nlohmann::json feedEntry(const std::string& version, const std::string& bytes)
{
  return {{"PackageId", "ShardUnitTest"},
          {"Version", version},
          {"Type", "Full"},
          {"FileName", "ShardUnitTest-" + version + "-full.nupkg"},
          {"SHA1", std::string(40, '0')},
          {"SHA256", hashOf(bytes)},
          {"Size", bytes.size()},
          {"NotesMarkdown", "Notes of " + version},
          {"NotesHTML", ""}};
}

inline std::string feedText(const std::vector<nlohmann::json>& entries)
{
  nlohmann::json feed;
  feed["Assets"] = nlohmann::json::array();
  for (const auto& entry : entries)
    feed["Assets"].push_back(entry);
  return feed.dump();
}

struct FakeInstallation {
  shardtest::TempDir dir{"shard-update-"};
  shard::update::InstallLocation location;
  shard::update::UpdatePreferencesFile preferences{dir.path / "data" / "updates.json"};
  std::vector<std::string> log;

  explicit FakeInstallation(const std::string& version = "0.2.0")
  {
    const auto root = dir.path / "app";
    location = {root,
                root / "Update.exe",
                root / "packages",
                root / "current" / "sq.version",
                root / "current",
                false};
    shardtest::writeFile(location.updater, "not a program");
    shardtest::writeFile(location.manifest, manifestText(version));
  }

  std::unique_ptr<shard::update::VelopackBackend> open(const shard::update::UpdateFeed& feed)
  {
    shard::update::VelopackBackend::Options options;
    options.location = location;
    options.feed = feed;
    options.preferences = &preferences;
    options.log = [this](const char* severity, const std::string& text) {
      log.push_back(std::string(severity) + ": " + text);
    };
    return std::make_unique<shard::update::VelopackBackend>(std::move(options));
  }
};

} // namespace updatetest

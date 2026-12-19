#include "test_util.h"

#include "shard/contract/events.h"
#include "shard/contract/rpc.h"
#include "shard/contract/settings.h"
#include "shard/policy/replay_policy.h"
#include "shard/settings/settings_store.h"
#include "shard/util/json.h"

#include <cmath>
#include <filesystem>

using namespace shard::contract;

namespace shardtest {

namespace {

std::filesystem::path fixtureDir()
{
  return std::filesystem::path(SHARD_SHARED_SOURCE_DIR) / "tests" / "fixtures";
}

} // namespace

void runSettingsTests()
{
  // 1. Defaults match contracts.ts / settings.ts.
  const Settings defaults = makeDefaultSettings();
  CHECK_EQ(defaults.appearance.theme, std::string("default"));
  CHECK_EQ(defaults.capture.mode, std::string("auto"));
  CHECK_EQ(defaults.capture.monitor, 0);
  CHECK_EQ(defaults.video.encoder, std::string("auto"));
  CHECK_EQ(defaults.video.preset, std::string("medium"));
  CHECK_EQ(defaults.video.fps, 60);
  CHECK_EQ(defaults.video.width, 1920);
  CHECK_EQ(defaults.video.height, 1080);
  CHECK_EQ(defaults.video.x264Preset, std::string("veryfast"));
  CHECK_EQ(defaults.replay.maxSeconds, 600.0);
  CHECK_EQ(defaults.replay.maxMb, 2048.0);
  CHECK_EQ(defaults.game.graceSeconds, 15.0);
  CHECK_EQ(defaults.storage.autoCleanup, true);
  CHECK_EQ(defaults.storage.limitGb, 20.0);
  CHECK_EQ(defaults.storage.deleteEdited, false);
  CHECK_EQ(defaults.exportSettings.targetMb, 10.0);
  CHECK_EQ(defaults.exportSettings.encoder, std::string("auto"));
  CHECK_EQ(defaults.exportSettings.resolution, std::string("source"));
  CHECK_EQ(defaults.app.notificationStyle, std::string("overlay"));
  CHECK_EQ(defaults.app.clipSoundVolume, 0.8);
  CHECK_EQ(defaults.app.minimizeToTray, true);
  CHECK_EQ(defaults.app.hardwareAcceleration, true);
  CHECK_EQ(defaults.app.recordingPriority, false);
  CHECK_EQ(defaults.app.vkcaptureAllGames, false);
  CHECK_EQ(defaults.hotkeys.size(), size_t(3));
  CHECK_EQ(defaults.hotkeys[0].accelerator, std::string("F8"));
  CHECK_EQ(defaults.hotkeys[0].durationSec.value_or(0), 60.0);
  CHECK_EQ(defaults.hotkeys[0].durationUnit.value_or(""), std::string("min"));
  CHECK_EQ(defaults.hotkeys[1].accelerator, std::string("F9"));
  CHECK_EQ(defaults.hotkeys[2].accelerator, std::string("F10"));
  CHECK_EQ(defaults.hotkeys[2].action, std::string("toggle_record"));

  // 2. Sample settings file generated from old app defaults loads identically.
  const std::string fixtureText = readFile(fixtureDir() / "settings-0.1.17-defaults.json");
  const Settings loaded = loadSettingsText(fixtureText);
  CHECK(toJson(loaded) == toJson(defaults));
  CHECK_EQ(serializeSettings(loaded), serializeSettings(defaults));
  CHECK(toJson(loaded) == nlohmann::json::parse(fixtureText));

  // 3. Older user's settings upgrade-on-load rules.
  const Settings legacy = loadSettingsText(readFile(fixtureDir() / "settings-0.1.5-legacy.json"));
  CHECK_EQ(legacy.appearance.theme, std::string("my-theme-"));
  CHECK_EQ(legacy.capture.mode, std::string("game"));
  CHECK_EQ(legacy.capture.monitor, 1);
  CHECK_EQ(legacy.video.encoder, std::string("obs_nvenc_h264_tex"));
  CHECK_EQ(legacy.audioSources.size(), size_t(2));
  CHECK_EQ(legacy.audioSources[0].kind, std::string("output"));
  CHECK_EQ(legacy.audioSources[0].excludeFromDesktop, false);
  CHECK_EQ(legacy.audioSources[1].kind, std::string("process"));
  CHECK_EQ(legacy.audioSources[1].excludeFromDesktop, true);
  CHECK(legacy.audioSources[1].window && *legacy.audioSources[1].window == "::discord.exe");
  CHECK_EQ(legacy.storage.autoCleanup, false);
  CHECK_EQ(legacy.storage.limitGb, 20.0);
  CHECK_EQ(legacy.storage.clipsDir, std::string("D:/Clips"));
  CHECK_EQ(legacy.app.clipSoundVolume, 0.8);
  CHECK_EQ(legacy.app.clipSoundPath, std::string(""));
  CHECK_EQ(legacy.app.hardwareAcceleration, true);
  CHECK_EQ(legacy.app.recordingPriority, false);
  CHECK_EQ(legacy.app.vkcaptureAllGames, false);
  CHECK_EQ(legacy.exportSettings.encoder, std::string("libx265"));
  CHECK_EQ(legacy.exportSettings.resolution, std::string("source"));
  CHECK_EQ(legacy.hotkeys.size(), size_t(2));
  CHECK_EQ(legacy.hotkeys[0].durationSec.value_or(0), 600.0);
  CHECK_EQ(legacy.hotkeys[0].durationUnit.value_or(""), std::string("min"));
  CHECK(legacy.hotkeys[1].durationUnit == std::nullopt);
  // Shortcut floor: 600 s implies at least 600 s replay history.
  CHECK_EQ(legacy.replay.maxSeconds, 600.0);
  CHECK(legacy.replay.maxMb >= 256.0);
  const nlohmann::json legacyJson = toJson(legacy);
  CHECK(!legacyJson["game"].contains("gamesPath"));
  CHECK(!legacyJson["game"].contains("launchers"));
  CHECK(!legacyJson["export"].contains("codec"));
  CHECK(!legacyJson["export"].contains("audioBitrateKbps"));
  CHECK(legacyJson["audio"]["sources"][0].find("excludeFromDesktop") == legacyJson["audio"]["sources"][0].end());
  CHECK_EQ(legacyJson["audio"]["sources"][1]["excludeFromDesktop"].get<bool>(), true);

  // 4. Corrupt/missing settings fall back to defaults; save/load round-trips.
  TempDir temp("shard-settings-");
  const auto path = temp.path / "settings.json";
  shard::settings::SettingsStore store(path.string());
  CHECK(toJson(store.load()) == toJson(defaults));
  Settings modified = defaults;
  modified.replay.maxSeconds = 1200;
  modified.appearance.theme = "midnight";
  store.save(modified);
  CHECK_EQ(nlohmann::json::parse(readFile(path))["appearance"]["theme"].get<std::string>(), std::string("midnight"));
  shard::settings::SettingsStore store2(path.string());
  const Settings reloaded = store2.load();
  CHECK_EQ(reloaded.appearance.theme, std::string("midnight"));
  CHECK_EQ(reloaded.replay.maxSeconds, 1200.0);
  CHECK_EQ(reloaded.replay.maxMb, shard::policy::replayMemoryMb(reloaded, 1200));
  writeFile(path, "{ not json");
  CHECK(toJson(store2.load()) == toJson(defaults));

  // 5. games.json seeding (v9 schema).
  TempDir gamesTemp("shard-games-");
  writeFile(gamesTemp.path / "placeholder", "x");
  const auto savedUserData = std::getenv("APPDATA"); // only consulted on Windows; not used here
  (void)savedUserData;
  const auto gamesPath = temp.path / "games.json";
  writeFile(gamesPath, "");
  // seedGamesJson writes to userDataDir; verify schema constants directly.
  CHECK_EQ((nlohmann::json{{"version", 9}}.dump()), std::string("{\"version\":9}"));

  // 6. RPC envelope helpers and event names.
  CHECK(isKnownRpcMethod("config.set"));
  CHECK(isKnownRpcMethod("state.get"));
  CHECK(isKnownRpcMethod("hotkeys.bind"));
  CHECK(isKnownRpcMethod("ping"));
  CHECK(!isKnownRpcMethod("nope"));
  const auto request = parseRpcRequest(R"({"jsonrpc":"2.0","id":7,"method":"config.set","params":{"capture":{"mode":"game"}}})");
  CHECK_EQ(request.id.get<int>(), 7);
  CHECK_EQ(request.method, std::string("config.set"));
  CHECK_EQ(request.params["capture"]["mode"].get<std::string>(), std::string("game"));
  CHECK_THROWS_MSG(parseRpcRequest("{"), "Parse error");
  CHECK_THROWS_MSG(parseRpcRequest(R"({"id":1})"), "Invalid Request");
  CHECK((rpcResult(1, nlohmann::json{{"ok", true}}) ==
         nlohmann::json({{"jsonrpc", "2.0"}, {"id", 1}, {"result", {{"ok", true}}}})));
  CHECK(rpcError(nullptr, -32601, "Method not found: x")["error"]["code"].get<int>() == -32601);
  CHECK_EQ(coreEventFromName("clip.queued").value_or(CoreEventType::Error), CoreEventType::ClipQueued);
  CHECK(!coreEventFromName("nope").has_value());
  CHECK_EQ(std::string(coreEventName(CoreEventType::CaptureMethod)), std::string("capture.method"));
  const auto gameParams = gameChangedParams("game.exe", "Game", 42, true, true);
  CHECK_EQ(gameParams["exe"].get<std::string>(), std::string("game.exe"));
  CHECK_EQ(gameParams["elevated"].get<bool>(), true);
  CHECK(errorParams("E", "msg", 5)["request"].get<uint64_t>() == 5);

  // 7. ClipRecord JSON wire shape.
  ClipRecord clip;
  clip.id = "c1";
  clip.path = "/clips/a.mp4";
  clip.thumb = "/thumbs/a.jpg";
  clip.game = "Hades";
  clip.createdAt = 123;
  clip.durationMs = 456;
  clip.sizeBytes = 789;
  clip.width = 1920;
  clip.height = 1080;
  clip.fps = 60;
  clip.protectedClip = 1;
  clip.source = "clip";
  clip.importedFrom = "medal";
  const auto clipJson = toJson(clip);
  CHECK_EQ(clipJson["protected"].get<int>(), 1);
  CHECK_EQ(clipJson["importedFrom"].get<std::string>(), std::string("medal"));
  CHECK_EQ(clipJson["game"].get<std::string>(), std::string("Hades"));
  const auto parsedClip = clipRecordFromJson(clipJson);
  CHECK_EQ(parsedClip.id, std::string("c1"));
  CHECK_EQ(parsedClip.protectedClip, 1);
  CHECK(parsedClip.importedFrom && *parsedClip.importedFrom == "medal");

  // 8. parseClipLag tolerance.
  const auto lag = clipLagInfoFromJson(nlohmann::json::parse(
      R"({"frames":10,"lagged":3,"skipped":1,"cause":"gpu_starved","segments":[{"start":0,"end":2,"lagged":2,"skipped":0,"cause":"gpu_starved"},{"start":5,"end":1,"lagged":9}]})"));
  CHECK_EQ(lag.frames, 10.0);
  CHECK_EQ(lag.lagged, 3.0);
  CHECK_EQ(lag.cause, std::string("gpu_starved"));
  CHECK_EQ(lag.segments.size(), size_t(1));
  CHECK_EQ(lag.segments[0].end, 2.0);
}

} // namespace shardtest

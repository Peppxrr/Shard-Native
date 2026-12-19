// Reading what the core sends. The shared contract writes these shapes; only
// the app has to read them back. Wrong or missing fields become defaults, so a
// newer or older core never breaks a page.
#pragma once

#include "services/app_services.h"

namespace shard::ui::services {

std::vector<contract::GameInfo> gamesFromJson(const nlohmann::json& j);
std::vector<std::string> stringsFromJson(const nlohmann::json& j);
contract::GameSessionInfo gameSessionFromJson(const nlohmann::json& j);
std::vector<contract::GameSessionInfo> gameSessionsFromJson(const nlohmann::json& j);
contract::DetectionExplain detectionFromJson(const nlohmann::json& j);
std::vector<contract::AudioDeviceInfo> audioDevicesFromJson(const nlohmann::json& j);
std::vector<contract::MonitorInfo> monitorsFromJson(const nlohmann::json& j);
std::vector<VideoEncoderInfo> videoEncodersFromJson(const nlohmann::json& j);
contract::HotkeyBindResult hotkeyBindResultFromJson(const nlohmann::json& j);
contract::CoreState coreStateFromJson(const nlohmann::json& j);

// The parts of the settings the core needs, as config.set parameters.
nlohmann::json coreConfig(const contract::Settings& settings, const std::string& gamesPath);

} // namespace shard::ui::services

// What is said to org.freedesktop.portal.ScreenCast and what its answers mean.
// The D-Bus side (screencast_portal.cpp) turns messages into JSON, so this part
// is tested without a bus.
#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace shard::capture {

// Object paths the portal derives from the caller's bus name and token. Known
// in advance, they let the caller listen before it asks.
std::string portalRequestPath(const std::string& uniqueName, const std::string& token);

// org.freedesktop.portal.Request::Response.
enum class PortalAnswer { Granted, Cancelled, Failed };
PortalAnswer portalAnswer(uint32_t response);

// The pointer has to be part of the picture; anything else is the portal's
// business. 0 when the portal is too old to be told.
uint32_t portalCursorMode(uint32_t version, uint32_t availableModes);

std::optional<std::string> portalSessionHandle(const nlohmann::json& results);

struct PortalStream {
  uint32_t nodeId = 0;
  std::optional<uint64_t> serial; // since version 6; names the node for good
  std::string restoreToken;       // "" when the permission was not remembered
};
std::optional<PortalStream> portalStream(const nlohmann::json& results);

// The token that repeats the last choice without a dialog. It works once, the
// answer brings the next one. It belongs to the configured monitor: for another
// one the user has to choose again. The file is the old app's.
std::string loadRestoreToken(const std::filesystem::path& file, int monitor);
bool saveRestoreToken(const std::filesystem::path& file, int monitor, const std::string& token);

} // namespace shard::capture

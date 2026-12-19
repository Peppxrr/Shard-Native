// Registration of the graphics hook as an implicit Vulkan layer.
//
// Vulkan has no function to detour reliably, so the hook captures it as a
// layer, which the Vulkan loader only loads into programs when the layer's
// manifest is registered. Registration is per user and persistent; the app
// decides when to do it. Nothing in the capture path calls this.
#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

namespace shard::hook {

// Adds this payload's two manifests and drops registrations of Shard manifests
// whose files are gone (an older install). When the payload is incomplete or
// fails verification, its entries are removed. Entries of other programs, OBS
// Studio's included, are never touched. `root` is HKEY_CURRENT_USER except in
// tests.
bool registerVulkanLayer(const std::filesystem::path& payloadDirectory, std::string& error,
                         HKEY root = HKEY_CURRENT_USER);
// Removes this payload's entries.
void unregisterVulkanLayer(const std::filesystem::path& payloadDirectory, HKEY root = HKEY_CURRENT_USER);
bool vulkanLayerRegistered(const std::filesystem::path& payloadDirectory, HKEY root = HKEY_CURRENT_USER);

} // namespace shard::hook

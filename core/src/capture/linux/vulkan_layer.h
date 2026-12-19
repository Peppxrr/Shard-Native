// Puts the obs-vkcapture libraries that ship with Shard where Vulkan games
// find them: copies in the user's data folder and a manifest for the Vulkan
// loader. Only files, no OS calls, so the tests run on every platform.
//
// The layer loads into a game only when the game's environment says
// OBS_VKCAPTURE=1; registering it changes nothing for other programs.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace shard::capture::vkcapture {

inline constexpr char kLayerLibrary[] = "libVkLayer_obs_vkcapture.so";
inline constexpr char kGlLibrary[] = "libobs_glcapture.so";

std::string layerManifest(const std::string& libraryPath);

// `payload` holds the built libraries, `dataHome` is $XDG_DATA_HOME,
// `systemLayers` are the folders a distribution package puts its manifest in:
// with one there Shard's own copy would load the layer twice, and is removed.
bool installLayer(const std::filesystem::path& payload, const std::filesystem::path& dataHome,
                  const std::vector<std::filesystem::path>& systemLayers, std::string& error);
void removeLayer(const std::filesystem::path& dataHome);

} // namespace shard::capture::vkcapture

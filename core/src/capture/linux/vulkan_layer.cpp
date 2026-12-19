#include "capture/linux/vulkan_layer.h"

#include "platform/linux/text_file.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>

namespace shard::capture::vkcapture {

namespace fs = std::filesystem;

namespace {

fs::path libraryDir(const fs::path& dataHome) { return dataHome / "shard" / "vkcapture"; }

fs::path manifestFile(const fs::path& dataHome)
{
  return dataHome / "vulkan" / "implicit_layer.d" / "shard_obs_vkcapture_64.json";
}

bool sameContent(const fs::path& a, const fs::path& b)
{
  std::error_code ec;
  const auto size = fs::file_size(a, ec);
  if (ec || size != fs::file_size(b, ec) || ec)
    return false;
  std::ifstream left(a, std::ios::binary), right(b, std::ios::binary);
  return std::equal(std::istreambuf_iterator<char>(left), {}, std::istreambuf_iterator<char>(right), {});
}

// A running game may have the old library open. A rename leaves it that one;
// writing into the file would crash the game.
bool copyLibrary(const fs::path& from, const fs::path& to, std::string& error)
{
  if (sameContent(from, to))
    return true;
  std::error_code ec;
  fs::path fresh = to;
  fresh += ".new";
  fs::copy_file(from, fresh, fs::copy_options::overwrite_existing, ec);
  if (!ec)
    fs::rename(fresh, to, ec);
  if (ec)
    error = to.string() + ": " + ec.message();
  return !ec;
}

} // namespace

std::string layerManifest(const std::string& libraryPath)
{
  const nlohmann::ordered_json manifest = {
      {"file_format_version", "1.1.2"},
      {"layer",
       {{"name", "VK_LAYER_OBS_vkcapture_64"},
        {"type", "GLOBAL"},
        {"library_path", libraryPath},
        {"api_version", "1.3.221"},
        {"implementation_version", "1"},
        {"description", "Open Broadcaster Software capture layer, installed by Shard"},
        {"functions", {{"vkNegotiateLoaderLayerInterfaceVersion", "OBS_Negotiate"}}},
        {"enable_environment", {{"OBS_VKCAPTURE", "1"}}},
        {"disable_environment", {{"DISABLE_OBS_VKCAPTURE", "1"}}}}}};
  return manifest.dump(2) + "\n";
}

bool installLayer(const fs::path& payload, const fs::path& dataHome, const std::vector<fs::path>& systemLayers,
                  std::string& error)
{
  std::error_code ec;
  for (const auto& dir : systemLayers) {
    if (fs::exists(dir / "obs_vkcapture_64.json", ec)) {
      removeLayer(dataHome);
      return true;
    }
  }
  for (const char* library : {kLayerLibrary, kGlLibrary}) {
    if (!fs::exists(payload / library, ec)) {
      error = std::string(library) + " is not part of this build";
      return false;
    }
  }
  fs::create_directories(libraryDir(dataHome), ec);
  for (const char* library : {kLayerLibrary, kGlLibrary})
    if (!copyLibrary(payload / library, libraryDir(dataHome) / library, error))
      return false;
  const fs::path manifest = manifestFile(dataHome);
  fs::create_directories(manifest.parent_path(), ec);
  if (!platform::writeFileIfChanged(manifest, layerManifest((libraryDir(dataHome) / kLayerLibrary).string()))) {
    error = manifest.string() + " cannot be written";
    return false;
  }
  return true;
}

void removeLayer(const fs::path& dataHome)
{
  // The manifest first: without it nothing looks for the libraries.
  std::error_code ec;
  fs::remove(manifestFile(dataHome), ec);
  fs::remove_all(libraryDir(dataHome), ec);
}

} // namespace shard::capture::vkcapture

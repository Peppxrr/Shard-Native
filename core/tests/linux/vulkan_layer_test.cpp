// Installing the obs-vkcapture layer for one user.
#include "linux_logic_tests.h"

#include "capture/linux/vulkan_layer.h"
#include "test_util.h"

#include <nlohmann/json.hpp>

#include <filesystem>

namespace {

namespace fs = std::filesystem;
using namespace shard::capture::vkcapture;

} // namespace

void testVulkanLayer()
{
  const shardtest::TempDir dir;
  const fs::path payload = dir.path / "core" / "vkcapture", data = dir.path / "data", system = dir.path / "system";
  const fs::path libraries = data / "shard" / "vkcapture";
  const fs::path manifest = data / "vulkan" / "implicit_layer.d" / "shard_obs_vkcapture_64.json";
  std::string error;

  // A build without the libraries leaves nothing behind.
  CHECK(!installLayer(payload, data, {system}, error));
  CHECK(error.find(kLayerLibrary) != std::string::npos);
  CHECK(!fs::exists(data));

  shardtest::writeFile(payload / kLayerLibrary, "layer 1");
  shardtest::writeFile(payload / kGlLibrary, "gl 1");
  CHECK(installLayer(payload, data, {system}, error));
  CHECK_EQ(shardtest::readFile(libraries / kLayerLibrary), std::string("layer 1"));
  CHECK_EQ(shardtest::readFile(libraries / kGlLibrary), std::string("gl 1"));
  const auto json = nlohmann::json::parse(shardtest::readFile(manifest), nullptr, false);
  CHECK(json.is_object());
  const auto& layer = json["layer"];
  CHECK_EQ(layer["name"].get<std::string>(), std::string("VK_LAYER_OBS_vkcapture_64"));
  CHECK_EQ(layer["library_path"].get<std::string>(), (libraries / kLayerLibrary).string());
  CHECK_EQ(layer["functions"]["vkNegotiateLoaderLayerInterfaceVersion"].get<std::string>(), std::string("OBS_Negotiate"));
  // The loader ignores an implicit layer without a way to turn it off.
  CHECK_EQ(layer["disable_environment"]["DISABLE_OBS_VKCAPTURE"].get<std::string>(), std::string("1"));
  CHECK_EQ(layer["enable_environment"]["OBS_VKCAPTURE"].get<std::string>(), std::string("1"));

  // The next start writes nothing, an update replaces the libraries.
  const auto written = fs::last_write_time(libraries / kLayerLibrary);
  CHECK(installLayer(payload, data, {system}, error));
  CHECK(fs::last_write_time(libraries / kLayerLibrary) == written);
  shardtest::writeFile(payload / kLayerLibrary, "layer 2");
  CHECK(installLayer(payload, data, {system}, error));
  CHECK_EQ(shardtest::readFile(libraries / kLayerLibrary), std::string("layer 2"));
  CHECK(!fs::exists(libraries / (std::string(kLayerLibrary) + ".new")));

  // The distribution's own package takes over.
  shardtest::writeFile(system / "obs_vkcapture_64.json", "{}");
  CHECK(installLayer(payload, data, {system}, error));
  CHECK(!fs::exists(manifest));
  CHECK(!fs::exists(libraries));

  fs::remove(system / "obs_vkcapture_64.json");
  CHECK(installLayer(payload, data, {system}, error));
  removeLayer(data);
  CHECK(!fs::exists(manifest));
  CHECK(!fs::exists(libraries));
  CHECK(fs::exists(data / "vulkan" / "implicit_layer.d")); // other layers may live there
}

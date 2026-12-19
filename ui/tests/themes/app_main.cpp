#include "app_tests.h"

#include "runtime/app_entry.h"
#include "widgets/gallery.h"
#include "widgets/widgets.h"

using namespace shard::ui;

// "--narrow": the built-in themes in the smallest window.
int main(int argc, char** argv)
{
  const bool narrow = argc > 1 && std::string(argv[1]) == "--narrow";
  const shardtest::TempDir temp("shard-theme-app-");
  RuntimeOptions options;
  options.offscreen = options.software = true;
  options.assets = SHARD_SOURCE_DIR "/ui/assets";
  options.width = narrow ? 640 : 960;
  options.height = narrow ? 440 : 700;
  options.fixture = {{"scenario", "replay"}};
  const auto folder = temp.path.u8string();
  options.userData.assign(folder.begin(), folder.end());
  std::filesystem::create_directories(temp.path / "Themes");
  std::filesystem::copy(std::filesystem::path(SHARD_SOURCE_DIR) / "ui/tests/themes/fixtures/sample", temp.path / "Themes" / "Sample",
                        std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (ui) {
    registerWidgets(*ui);
    registerApp(*ui);
    registerGallery(*ui);
    ui->step(0.02);
    if (!narrow) {
      themetest::testEngine(*ui, temp.path);
      themetest::testPopovers(*ui);
    }
    themetest::testBuiltins(*ui, !narrow);
    CHECK_EQ(ui->problems(), 0);
    releaseApp();
  }
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

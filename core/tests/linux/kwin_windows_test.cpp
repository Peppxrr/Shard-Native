#include "linux_logic_tests.h"
#include "test_util.h"

#include "platform/linux/kwin_windows.h"

using namespace shard;
using namespace shard::platform;

namespace {

// Two monitors: 4K at 150 % on the left, full HD on the right.
const char* const kReport = R"({
  "windows": [
    {"id":"{a}","pid":10,"caption":"Panel","cls":"plasmashell","client":[0,1400,2560,40],"special":true,
     "normal":false,"dialog":false,"desktop":true},
    {"id":"{b}","pid":20,"caption":"Elden Ring","cls":"steam_app_1245620","client":[100,50,1280,720],"normal":true,
     "desktop":true,"active":true,"fullScreen":false,"minimized":false,"hidden":false,"skipTaskbar":false},
    {"id":"{c}","pid":30,"caption":"Editor","cls":"kate","client":[2600,10,800,600],"normal":true,"minimized":true,
     "hidden":true,"desktop":true},
    {"id":"{d}","pid":40,"caption":"Hidden","cls":"x","client":[0,0,800,600],"normal":true,"hidden":true},
    {"id":"{e}","pid":50,"caption":"Elsewhere","cls":"y","client":[0,0,800,600],"normal":true,"desktop":false},
    {"caption":"no id"}, 7
  ],
  "outputs": [
    {"name":"HDMI-A-1","geometry":[2560,0,1920,1080],"scale":1},
    {"name":"DP-1","geometry":[0,0,2560,1440],"scale":1.5}
  ]})";

void testReport()
{
  kwin::WindowHandles handles;
  const auto report = kwin::parseReport(kReport, handles);
  CHECK(report.has_value());
  if (!report)
    return;
  CHECK_EQ(report->windows.size(), size_t{4});
  CHECK_EQ(report->foregroundPid, 20u);
  CHECK_EQ(report->outputs.size(), size_t{2});
  if (report->windows.size() != 4)
    return;
  const auto& panel = report->windows[0];
  CHECK(!panel.eligible && panel.onScreen && !panel.captureable);
  const auto& game = report->windows[1];
  CHECK(game.eligible && game.onScreen && game.captureable && !game.minimized && !game.fullscreen);
  CHECK_EQ(game.pid, 20u);
  CHECK_EQ(game.title, std::string("Elden Ring"));
  CHECK_EQ(game.cls, std::string("steam_app_1245620"));
  CHECK_EQ(game.area, static_cast<long>(1280 * 720 * 2.25));
  const auto& editor = report->windows[2];
  CHECK(editor.minimized && !editor.eligible && !editor.captureable);
  const auto& elsewhere = report->windows[3];
  CHECK(!elsewhere.eligible && !elsewhere.onScreen);

  // Handles follow the window, not its place in the list.
  const auto again = kwin::parseReport(R"({"windows":[{"id":"{new}"},{"id":"{b}"}]})", handles);
  CHECK(again && again->windows.size() == 2);
  if (again && again->windows.size() == 2) {
    CHECK_EQ(again->windows[1].handle, game.handle);
    CHECK(again->windows[0].handle != panel.handle && again->windows[0].handle != 0);
  }
  for (const char* bad : {"", "[]", "{\"windows\":", "3"})
    CHECK(!kwin::parseReport(bad, handles));
  const auto odd = kwin::parseReport(
      R"({"windows":[{"id":"{z}","pid":-4,"client":["a",1,2],"caption":5}],"outputs":[{"geometry":[1,2],"scale":0}]})",
      handles);
  CHECK(odd && odd->windows.size() == 1 && odd->windows[0].pid == 0 && odd->windows[0].width == 0);
  CHECK(odd && odd->outputs.size() == 1 && odd->outputs[0].scale == 1.0);
}

void testGeometry()
{
  kwin::WindowHandles handles;
  const auto report = kwin::parseReport(kReport, handles);
  if (!report || report->windows.size() != 4)
    return;
  const auto outputs = kwin::sortedOutputs(report->outputs);
  CHECK_EQ(outputs[0].name, std::string("DP-1"));
  TopLevelWindow game = report->windows[1];
  CHECK_EQ(kwin::outputOf(outputs, game), 0);
  CHECK((kwin::clientSize(outputs, game) == CaptureSize{1920, 1080}));

  auto crop = kwin::streamCrop(outputs, 0, game, 3840, 2160);
  CHECK(crop.valid);
  CHECK_EQ(crop.left, 150u);
  CHECK_EQ(crop.top, 75u);
  CHECK_EQ(crop.right, 3840u - 150 - 1920);
  CHECK_EQ(crop.bottom, 2160u - 75 - 1080);
  CHECK((crop.clientSize == CaptureSize{1920, 1080}));

  CHECK(!kwin::streamCrop(outputs, 1, game, 3840, 2160).valid); // the stream shows the other monitor
  CHECK(!kwin::streamCrop(outputs, 0, game, 1920, 1080).valid); // or the user picked another one
  CHECK(!kwin::streamCrop(outputs, 0, game, 0, 0).valid);
  // Half out of the picture: only the visible part.
  game.x = -700;
  crop = kwin::streamCrop(outputs, 0, game, 3840, 2160);
  CHECK(!crop.valid); // its centre is on no output
  game.x = -600;
  crop = kwin::streamCrop(outputs, 0, game, 3840, 2160);
  CHECK(crop.valid && crop.left == 0 && crop.clientSize.width == 1020);
  game.x = 100;
  game.fullscreen = true;
  CHECK(!kwin::streamCrop(outputs, 0, game, 3840, 2160).valid);
  game.fullscreen = false;
  game.minimized = true;
  CHECK(!kwin::streamCrop(outputs, 0, game, 3840, 2160).valid);
  CHECK(!kwin::clientSize(outputs, TopLevelWindow{}));
  CHECK_EQ(kwin::outputOf({}, report->windows[1]), -1);
}

} // namespace

void testKwinWindows()
{
  testReport();
  testGeometry();
}

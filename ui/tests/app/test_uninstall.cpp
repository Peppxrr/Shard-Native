// `shard --uninstall` without a window and with made-up work: nothing on this
// PC is removed.
#include "page_test.h"

#include "app/uninstall.h"
#include "runtime/tasks.h"

#include <chrono>
#include <thread>

using namespace pagetest;
using app::UninstallScreen;
using app::UninstallWork;
using services::Keep;

namespace {

struct Screen {
  std::unique_ptr<Runtime> ui;
  std::unique_ptr<UninstallScreen> screen;
  // What the work answers, and what it was asked.
  services::OwnFiles files;
  std::string obstacle;
  bool priorityGone = true, starts = true;
  std::vector<std::string> left;
  std::vector<std::string> log;

  Screen(int width, int height)
  {
    RuntimeOptions options;
    options.offscreen = options.software = true;
    options.assets = SHARD_TEST_ASSETS;
    options.width = width;
    options.height = height;
    std::string error;
    ui = Runtime::create(options, error);
    CHECK(ui != nullptr);
    registerWidgets(*ui);
    for (const char* sheet : {"tokens", "base", "shell"})
      ui->addStyle(std::string("rcss/") + sheet + ".rcss");
    files.folders = {"C:\\Users\\someone\\AppData\\Roaming\\Shard", "D:\\Videos\\Shard"};
    files.videos = 1642;
    files.videoBytes = 38.2 * 1024 * 1024 * 1024;
    files.elsewhere = 12;
  }
  ~Screen()
  {
    CHECK_EQ(ui->problems(), 0);
    screen.reset();
  }
  void open()
  {
    UninstallWork work;
    work.look = [this] { return files; };
    work.obstacle = [this] { return obstacle; };
    work.removePriority = [this] { return log.push_back("priority"), priorityGone; };
    work.remove = [this](Keep keep) {
      log.push_back(keep == Keep::Nothing ? "delete all" : keep == Keep::Clips ? "keep clips" : "keep all");
      return keep == Keep::Everything ? std::vector<std::string>() : left;
    };
    work.uninstall = [this] { return log.push_back("uninstall"), starts; };
    work.close = [this] { log.push_back("close"); };
    screen = std::make_unique<UninstallScreen>(*ui, std::move(work));
    settle();
  }
  void settle()
  {
    for (int i = 0; i < 200 && (i < 3 || !runtime::detail::quiet()); ++i) {
      ui->step(0.02);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ui->step(0.02);
  }
  void press(const std::string& selector)
  {
    CHECK(visible(*ui, selector));
    if (Rml::Element* element = uitest::find(*ui, selector))
      element->ScrollIntoView(Rml::ScrollAlignment::Nearest);
    ui->step(0.02);
    uitest::click(*ui, selector);
    settle();
  }
  void choose(const std::string& value) { press("shard-choices button[value=\"" + value + "\"]"); }
  std::string body() { return uitest::text(*ui, ".uninstall__body"); }
  std::vector<std::string> asked() { return std::exchange(log, {}); }
};

using Asked = std::vector<std::string>;

void testChoices(int width, int height)
{
  const std::string size = "uninstall_" + std::to_string(width) + "_";
  Screen s(width, height);
  s.open();
  Runtime& ui = *s.ui;
  CHECK(s.body().find("C:\\Users\\someone\\AppData\\Roaming\\Shard and D:\\Videos\\Shard") != std::string::npos);
  CHECK(s.body().find("1,642 clips (38.2 GB)") != std::string::npos);
  CHECK(s.body().find("12 exported videos in other folders of yours stay.") != std::string::npos);
  picture(ui, size + "keep");
  // Nothing is deleted unless someone chooses that.
  CHECK_EQ(uitest::text(ui, "#uninstall-keep"), std::string("Uninstall"));
  CHECK(!visible(ui, "#uninstall-delete") && !visible(ui, "#uninstall-skip") && !visible(ui, ".uninstall__problem"));
  s.press("#uninstall-keep");
  CHECK(s.asked() == (Asked{"priority", "keep all", "uninstall", "close"}));
  CHECK(s.screen->working()); // it is over; a second click does nothing
  uitest::click(ui, "#uninstall-keep");
  uitest::click(ui, "#uninstall-cancel");
  s.settle();
  CHECK(s.asked().empty());

  s.screen.reset();
  s.open();
  s.choose("clips");
  CHECK_EQ(uitest::text(ui, "#uninstall-delete"), std::string("Uninstall and delete"));
  CHECK(!visible(ui, "#uninstall-keep"));
  s.press("#uninstall-delete");
  CHECK(s.asked() == (Asked{"priority", "keep clips", "uninstall", "close"}));

  s.screen.reset();
  s.open();
  s.choose("nothing");
  picture(ui, size + "delete");
  s.press("#uninstall-cancel");
  CHECK(s.asked() == Asked{"close"});
  s.left = {"C:\\Users\\someone\\AppData\\Roaming\\Shard\\logs\\a file with a rather long name that does not fit on one line.log", "b", "c", "d", "e", "f"};
  s.press("#uninstall-delete");
  CHECK(s.asked() == (Asked{"priority", "delete all"})); // the program stays until this is decided
  CHECK_EQ(uitest::text(ui, ".uninstall__problem h3"), std::string("Some files were not deleted"));
  CHECK(s.body().find("and 2 more") != std::string::npos);
  CHECK_EQ(uitest::text(ui, "#uninstall-delete"), std::string("Try again"));
  if (Rml::Element* problem = uitest::find(ui, ".uninstall__problem"))
    problem->ScrollIntoView(false);
  picture(ui, size + "left");
  s.left.clear();
  s.press("#uninstall-delete");
  CHECK(s.asked() == (Asked{"priority", "delete all", "uninstall", "close"}));

  for (const char* selector : {"h1", ".uninstall__actions", "#uninstall-cancel", ".window-controls"})
    if (Rml::Element* e = uitest::find(ui, selector); CHECK(e != nullptr), e)
      CHECK(e->GetAbsoluteLeft() >= 0 && e->GetAbsoluteLeft() + e->GetOffsetWidth() <= static_cast<float>(width) + 0.5f &&
            e->GetAbsoluteTop() + e->GetOffsetHeight() <= static_cast<float>(height) + 0.5f);
}

void testProblems()
{
  Screen s(720, 560);
  s.files = {{"C:\\Shard"}, 1, 5e9, {}, 1, false};
  s.obstacle = "A game still uses Shard's capture.";
  s.open();
  Runtime& ui = *s.ui;
  CHECK(s.body().find("1 clip (") != std::string::npos && s.body().find("1 exported video in other folders of yours stays.") != std::string::npos);
  s.choose("nothing");
  s.press("#uninstall-delete");
  CHECK(s.asked().empty());
  CHECK(s.body().find(s.obstacle) != std::string::npos);
  CHECK(!visible(ui, "#uninstall-skip"));
  s.obstacle.clear();

  // Declined at the administrator prompt, then files that are in use: going on
  // without one of them does not skip the other.
  s.priorityGone = false;
  s.press("#uninstall-delete");
  CHECK(s.asked() == Asked{"priority"});
  picture(ui, "uninstall_priority");
  s.left = {"a"};
  s.press("#uninstall-skip");
  CHECK(s.asked() == Asked{"delete all"});
  s.press("#uninstall-skip");
  CHECK(s.asked() == (Asked{"keep all", "uninstall", "close"}));

  s.screen.reset();
  s.left.clear();
  s.priorityGone = true;
  s.starts = false;
  s.files.unreadable = true;
  s.open();
  CHECK(s.body().find("The library is damaged.") != std::string::npos);
  s.press("#uninstall-keep");
  CHECK(s.asked() == (Asked{"priority", "keep all", "uninstall"}));
  CHECK(!s.screen->working() && !visible(ui, "#uninstall-skip"));
  CHECK_EQ(uitest::text(ui, ".uninstall__problem h3"), std::string("The uninstaller did not start"));
}

} // namespace

int main(int argc, char** argv)
{
  if (argc > 1)
    g_pictures = argv[1];
  testChoices(720, 560);
  testChoices(480, 360);
  testChoices(1600, 900);
  testProblems();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

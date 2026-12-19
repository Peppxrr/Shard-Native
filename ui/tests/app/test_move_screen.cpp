// The first start after the old app: every state of the screen without a
// window, and the way through it with one (test_move_screen window).
#include "page_test.h"

#include "app/move.h"
#include "services/text.h"

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace pagetest;
using app::MoveScreen;
using Choice = MoveScreen::Choice;
using update::MigrationResult;
using update::MigrationStep;
using Status = MigrationResult::Status;

namespace {

void addStyles(Runtime& ui)
{
  registerWidgets(ui);
  for (const char* sheet : {"tokens", "base", "shell"})
    ui.addStyle(std::string("rcss/") + sheet + ".rcss");
}

std::string states(Runtime& ui)
{
  std::string all;
  Rml::ElementList list;
  ui.document()->QuerySelectorAll(list, ".move__step");
  for (Rml::Element* e : list)
    if (e->IsVisible()) // the row data-for copies is hidden
      all += (all.empty() ? "" : " ") + e->GetAttribute<Rml::String>("data-state", "");
  return all;
}

void testStates(int width, int height)
{
  RuntimeOptions options;
  options.offscreen = options.software = true;
  options.assets = SHARD_TEST_ASSETS;
  options.width = width;
  options.height = height;
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return;
  addStyles(*ui);
  const std::string size = "move_" + std::to_string(width) + "_";
  std::vector<Choice> chosen;
  {
    MoveScreen screen(*ui, [&](Choice choice) { chosen.push_back(choice); });
    ui->step(0.02);
    CHECK_EQ(uitest::text(*ui, "h1"), std::string("Moving to the new Shard"));
    CHECK_EQ(states(*ui), std::string("running waiting waiting waiting"));
    CHECK(!visible(*ui, ".move__actions"));
    screen.working(MigrationStep::Uninstall);
    ui->step(0.02);
    CHECK_EQ(states(*ui), std::string("done done running waiting"));
    picture(*ui, size + "working");

    const std::string primary = ".move__actions button:first-child", secondary = ".move__actions button:last-child";
    struct Case {
      Status status;
      const char *name, *title, *steps, *first, *second;
      Choice firstChoice, secondChoice;
    };
    const Case cases[] = {
        {Status::OldAppRunning, "running", "Close the old Shard app", "stuck waiting waiting waiting", "Try again", "", Choice::Again, Choice::Again},
        {Status::Failed, "failed", "The old app is still installed", "done done stuck waiting", "Remove it", "Keep it", Choice::Again, Choice::Keep},
        {Status::StillRemoving, "removing", "The old app is still being removed", "done done stuck waiting", "Try again", "Open Shard", Choice::Again, Choice::Continue},
        {Status::NotRemovable, "elsewhere", "The old app is still installed", "waiting waiting stuck waiting", "Open Shard", "Keep it", Choice::Continue, Choice::Keep},
        {Status::Moved, "moved", "Shard is ready", "done done done done", "Open Shard", "", Choice::Continue, Choice::Continue},
    };
    for (const Case& c : cases) {
      screen.working(MigrationStep::Uninstall);
      const std::string message = std::string("What happened, in a sentence that says where: C:\\Users\\someone\\AppData\\Local\\Programs\\Shard. ") + c.name;
      screen.finished({c.status, message, {}});
      ui->step(0.02);
      CHECK_EQ(uitest::text(*ui, "h1"), std::string(c.title));
      CHECK_EQ(states(*ui), std::string(c.steps));
      CHECK(uitest::text(*ui, ".move__text p").find(c.name) != std::string::npos);
      CHECK_EQ(uitest::text(*ui, primary), std::string(c.first));
      picture(*ui, size + c.name);
      chosen.clear();
      uitest::click(*ui, primary);
      ui->step(0.02);
      CHECK(chosen == std::vector<Choice>{c.firstChoice});
      CHECK_EQ(visible(*ui, secondary) && uitest::text(*ui, secondary) == c.second, *c.second != '\0');
      if (*c.second) {
        chosen.clear();
        uitest::click(*ui, secondary);
        ui->step(0.02);
        CHECK(chosen == std::vector<Choice>{c.secondChoice});
      }
    }
    // Everything inside the window, at every size.
    for (const char* selector : {"h1", ".move__text p", ".move__step:last-child", ".window-controls"}) {
      Rml::Element* e = uitest::find(*ui, selector);
      CHECK(e != nullptr);
      if (e)
        CHECK(e->GetAbsoluteLeft() >= 0 && e->GetAbsoluteLeft() + e->GetOffsetWidth() <= static_cast<float>(width) + 0.5f &&
              e->GetAbsoluteTop() + e->GetOffsetHeight() <= static_cast<float>(height) + 0.5f);
    }
  }
  CHECK_EQ(ui->problems(), 0);
}

// --- with a window -----------------------------------------------------------

struct Outcome {
  bool starts = false, shown = false;
  int runs = 0, keeps = 0;
};

// `results` one after the other, each taking `seconds`; `act` runs every 50 ms.
Outcome go(std::vector<Status> results, double seconds, bool hidden, const std::function<void(Runtime&, std::function<void()>&)>& act)
{
  RuntimeOptions options;
  options.software = true;
  options.assets = SHARD_TEST_ASSETS;
  options.activate = false;
  options.hidden = hidden;
  // Small and in a corner, for whoever uses the PC meanwhile.
  static const shardtest::TempDir folder;
  options.userData = services::fromPath(folder.path);
  std::ofstream(folder.path / "window.json") << R"({"x": 20, "y": 20, "width": 500, "height": 380})";
  Outcome outcome;
  std::string error;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return outcome;
  addStyles(*ui);
  std::function<void(MigrationStep)> step;
  std::function<void()> again;
  std::atomic<int> runs{0};
  app::MoveWork work;
  work.onStep = [&](auto handler) { step = std::move(handler); };
  work.keep = [&] { ++outcome.keeps; };
  work.run = [&] {
    const size_t at = static_cast<size_t>(runs++);
    step(MigrationStep::CloseOldApp);
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    return MigrationResult{at < results.size() ? results[at] : Status::Failed, "The message", {}};
  };
  const auto timer = runtime::every(0.05, [&] {
    outcome.shown = outcome.shown || ui->window()->state().visible;
    act(*ui, again);
  });
  const auto limit = runtime::after(5, [&] {
    CHECK(!"the screen did not end");
    ui->quit();
  });
  outcome.starts = app::goThroughMove(*ui, work, again);
  CHECK(!again);
  runtime::cancelTimer(timer);
  runtime::cancelTimer(limit);
  outcome.runs = runs;
  return outcome;
}

void pressFirst(Runtime& ui, std::function<void()>&)
{
  if (visible(ui, ".move__actions"))
    uitest::find(ui, ".move__actions button:first-child")->Click();
}

void testFlow(bool windows)
{
  const auto nothing = [](Runtime&, std::function<void()>&) {};
  // No old app: no screen, with and without a window.
  for (const bool hidden : {false, true}) {
    const Outcome none = go({Status::NotInstalled}, 0, hidden, nothing);
    CHECK(none.starts && !none.shown && none.runs == 1);
  }
  // In the tray it is done quietly, and a question waits for another start.
  for (const Status status : {Status::Moved, Status::Failed, Status::NotRemovable}) {
    const Outcome quiet = go({status}, 0.6, true, nothing);
    CHECK(quiet.starts && !quiet.shown && quiet.keeps == 0);
  }
  if (!windows)
    return;
  // Except for the old app running, which is asked about at once.
  const Outcome asked = go({Status::OldAppRunning, Status::Moved}, 0.5, true, pressFirst);
  CHECK(asked.starts && asked.shown && asked.runs == 2);
  // A quick answer is still shown.
  const Outcome quick = go({Status::Failed, Status::Moved}, 0, false, pressFirst);
  CHECK(quick.starts && quick.shown && quick.runs == 2);
  const Outcome kept = go({Status::Failed}, 0, false, [](Runtime& ui, std::function<void()>&) {
    if (visible(ui, ".move__actions"))
      uitest::find(ui, ".move__actions button:last-child")->Click();
  });
  CHECK(kept.starts && kept.keeps == 1 && kept.runs == 1);
  // Closing the window ends Shard, after the work if it is under way.
  const auto close = [](Runtime& ui, std::function<void()>&) {
    if (ui.window()->state().visible)
      uitest::find(ui, "[data-window-button=\"close\"]")->Click();
  };
  const Outcome closed = go({Status::Failed}, 0, false, close);
  CHECK(!closed.starts && closed.keeps == 0);
  const Outcome closedEarly = go({Status::Moved}, 0.9, false, close);
  CHECK(!closedEarly.starts && closedEarly.runs == 1);
  // Starting Shard again meanwhile takes that back.
  bool wasClosed = false;
  const Outcome back = go({Status::Moved}, 1.2, false, [&](Runtime& ui, std::function<void()>& again) {
    if (!wasClosed && ui.window()->state().visible) {
      uitest::find(ui, "[data-window-button=\"close\"]")->Click();
      wasClosed = true;
    } else if (wasClosed && !ui.window()->state().visible && again) {
      again();
    } else if (wasClosed) {
      pressFirst(ui, again);
    }
  });
  CHECK(back.starts);
}

} // namespace

int main(int argc, char** argv)
{
  if (argc > 1 && std::strcmp(argv[1], "window") == 0) {
    testFlow(true);
  } else {
    testFlow(false);
    if (argc > 1)
      g_pictures = argv[1];
    testStates(1280, 800);
    testStates(640, 440);
    testStates(3440, 1440);
  }
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

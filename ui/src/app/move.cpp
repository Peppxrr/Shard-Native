#include "app/move.h"

#include "runtime/runtime.h"
#include "runtime/tasks.h"
#include "services/text.h"
#include "update/update_log.h"

#include <RmlUi/Core/Context.h>

#include <atomic>
#include <chrono>
#include <future>
#include <optional>

namespace shard::ui::app {

using update::MigrationResult;
using update::MigrationStep;
using Status = MigrationResult::Status;

namespace {

constexpr const char* kQuitHint = "Right-click its tray icon and choose Quit.";
constexpr const char* kStays = "Your clips, settings, games and themes stay where they are.";

} // namespace

MoveScreen::MoveScreen(Runtime& runtime, std::function<void(Choice)> choose)
    : runtime_(runtime), choose_(std::move(choose)),
      steps_{{"Close the old app", ""}, {"Back up settings and library", ""}, {"Remove the old app", ""}, {"Update shortcuts", ""}}
{
  auto data = runtime_.context().CreateDataModel("move");
  if (auto step = data.RegisterStruct<Step>()) {
    step.RegisterMember("name", &Step::name);
    step.RegisterMember("state", &Step::state);
  }
  data.RegisterArray<std::vector<Step>>();
  data.Bind("title", &title_);
  data.Bind("text", &text_);
  data.Bind("hint", &hint_);
  data.Bind("primary", &primary_.label);
  data.Bind("secondary", &secondary_.label);
  data.Bind("steps", &steps_);
  // Later, because the choice may close this document.
  const auto on = [&](const char* name, const Button& button) {
    data.BindEventCallback(name, [this, &button](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
      if (!button.label.empty())
        runtime::post([choose = choose_, choice = button.choice] { choose(choice); });
    });
  };
  on("press_primary", primary_);
  on("press_secondary", secondary_);
  model_ = data.GetModelHandle();
  working(MigrationStep::CloseOldApp);
  runtime_.addStyle("rcss/move.rcss");
  runtime_.loadShell("rml/move.rml");
}

MoveScreen::~MoveScreen() { runtime_.context().RemoveDataModel("move"); }

void MoveScreen::markSteps(const char* current)
{
  for (size_t i = 0; i < steps_.size(); ++i)
    steps_[i].state = i < step_ ? "done" : i == step_ ? current : "waiting";
}

void MoveScreen::show(std::string title, std::string text, std::string hint, Button primary, Button secondary)
{
  title_ = std::move(title);
  text_ = std::move(text);
  hint_ = std::move(hint);
  primary_ = std::move(primary);
  secondary_ = std::move(secondary);
  model_.DirtyAllVariables();
}

void MoveScreen::working(MigrationStep step)
{
  step_ = static_cast<size_t>(step);
  markSteps("running");
  show("Moving to the new Shard", kStays,
       step == MigrationStep::CloseOldApp ? std::string("If the old Shard is still open, close it. ") + kQuitHint : std::string(), {}, {});
}

void MoveScreen::finished(const MigrationResult& result)
{
  const Button again{"Try again", Choice::Again}, open{"Open Shard", Choice::Continue}, keep{"Keep it", Choice::Keep};
  const std::string keeping = "If you keep it, run only one of the two at a time. Both save clips with the same hotkeys.";
  markSteps("stuck");
  switch (result.status) {
  case Status::Moved:
    step_ = steps_.size();
    markSteps("done");
    return show("Shard is ready", result.message, {}, open, {});
  case Status::OldAppRunning:
    step_ = static_cast<size_t>(MigrationStep::CloseOldApp);
    markSteps("stuck");
    return show("Close the old Shard app", result.message, kQuitHint, again, {});
  case Status::StillRemoving:
    return show("The old app is still being removed", result.message, {}, again, open);
  case Status::NotRemovable: // seen before anything was done
    for (Step& step : steps_)
      step.state = "waiting";
    steps_[static_cast<size_t>(MigrationStep::Uninstall)].state = "stuck";
    return show("The old app is still installed", result.message, keeping, open, keep);
  default:
    return show("The old app is still installed", result.message, keeping, {"Remove it", Choice::Again}, keep);
  }
}

bool moveFromOldApp(Runtime& runtime, const std::string& userData, std::function<void()>& showAgain)
{
  const auto folder = services::toPath(userData);
  update::UpdateLog log(folder / "logs", {});
  const auto migration = update::openElectronMigration(
      folder, [&log](const std::string& severity, const std::string& text) { log.write(severity.c_str(), text); });
  if (!migration || migration->done())
    return true;
  const MoveWork work{.run = [&] { return migration->run(); },
                      .onStep = [&](std::function<void(MigrationStep)> handler) { migration->onStep(std::move(handler)); },
                      .keep = [&] { migration->keepOldApp(); }};
  return goThroughMove(runtime, work, showAgain);
}

bool goThroughMove(Runtime& runtime, const MoveWork& move, std::function<void()>& showAgain)
{
  std::unique_ptr<MoveScreen> screen;
  std::future<MigrationResult> work;
  std::optional<MigrationResult> result; // empty while it works
  std::atomic<MigrationStep> step{MigrationStep::CloseOldApp};
  bool hidden = runtime.options().hidden, leaving = false, ended = false;

  // What the worker posts can come after this function has returned.
  const auto alive = std::make_shared<bool>(true);
  const auto end = [&](bool leave) {
    leaving = leave;
    ended = true;
    runtime.quit();
  };
  // Nothing to say, or nobody to say it to: from the tray the question is left
  // for a start with a window. The old app running is one that cannot wait,
  // because both would capture.
  const auto passes = [&](const MigrationResult& now) {
    return now.status == Status::AlreadyDone || now.status == Status::NotInstalled ||
           (hidden && now.status != Status::OldAppRunning);
  };
  const auto finish = [&] {
    if (!work.valid())
      return;
    result = work.get();
    if (leaving || passes(*result))
      return end(leaving);
    if (std::exchange(hidden, false))
      runtime.window()->show(false);
    screen->working(step);
    screen->finished(*result);
  };
  move.onStep([&, alive](MigrationStep now) {
    step = now;
    runtime::post([&, alive, now] {
      if (*alive && !result && !ended)
        screen->working(now);
    });
  });
  const auto start = [&] {
    result.reset();
    work = std::async(std::launch::async, [&, alive] {
      auto now = move.run();
      runtime::post([&, alive] {
        if (*alive)
          finish();
      });
      return now;
    });
  };
  const auto choose = [&](MoveScreen::Choice choice) {
    if (ended || !result) // pressed twice
      return;
    if (choice == MoveScreen::Choice::Again) {
      screen->working(step = MigrationStep::CloseOldApp);
      return start();
    }
    if (choice == MoveScreen::Choice::Keep)
      move.keep();
    end(false);
  };

  start();
  // Most first starts have no old app: no window for those.
  if (work.wait_for(std::chrono::milliseconds(400)) == std::future_status::ready) {
    result = work.get();
    if (passes(*result)) {
      *alive = false;
      return true;
    }
  }
  screen = std::make_unique<MoveScreen>(runtime, choose);
  if (result) {
    screen->working(step);
    screen->finished(*result);
    if (std::exchange(hidden, false))
      runtime::post([&, alive] {
        if (*alive)
          runtime.window()->show(false);
      });
  }
  // A removal that has begun goes on to its end, without the window if the
  // user closes it. Starting Shard again meanwhile brings it back.
  runtime.onCloseRequest([&] {
    if (result) {
      end(true);
    } else {
      leaving = true;
      runtime.window()->hide();
    }
    return false;
  });
  showAgain = [&] {
    leaving = hidden = false;
    runtime.window()->show(runtime.options().activate);
  };
  runtime.run();
  *alive = false;
  showAgain = {};
  runtime.onCloseRequest({});
  if (work.valid())
    work.wait();
  return ended && !leaving; // otherwise Windows ended it
}

} // namespace shard::ui::app

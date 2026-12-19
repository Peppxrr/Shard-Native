#include "app/uninstall.h"

#include "app/format.h"
#include "platform/environment.h"
#include "platform/single_instance.h"
#include "runtime/app_entry.h"
#include "runtime/runtime.h"
#include "services/real_services.h"
#include "services/recording_priority.h"
#include "services/text.h"
#include "update/installer_hooks.h"
#include "update/install_location.h"
#include "widgets/widgets.h"

#include "shard/contract/settings.h"

#include <RmlUi/Core/Context.h>

#include <cstdio>

namespace shard::ui::app {

using services::Keep;
using services::OwnFiles;

namespace {

constexpr size_t kShownFiles = 4;

Keep keepOf(const std::string& choice)
{
  return choice == "nothing" ? Keep::Nothing : choice == "clips" ? Keep::Clips : Keep::Everything;
}

} // namespace

UninstallScreen::UninstallScreen(Runtime& runtime, UninstallWork work) : runtime_(runtime), work_(std::move(work))
{
  auto data = runtime_.context().CreateDataModel("uninstall");
  data.RegisterArray<std::vector<std::string>>();
  data.Bind("keep", &keep_);
  data.Bind("places", &places_);
  data.Bind("clips", &clips_);
  data.Bind("elsewhere", &elsewhere_);
  data.Bind("problem", &problem_);
  data.Bind("problem_text", &problemText_);
  data.Bind("left", &left_);
  data.Bind("working", &working_);
  data.Bind("can_skip", &canSkip_);
  const auto on = [&](const char* name, std::function<void()> act) {
    data.BindEventCallback(name, [this, act = std::move(act)](Rml::DataModelHandle, Rml::Event&, const Rml::VariantList&) {
      if (!working_)
        act();
    });
  };
  on("uninstall", [this] { start(); });
  on("skip", [this] {
    (stopped_ == Step::Priority ? skipPriority_ : skipFiles_) = true;
    start();
  });
  // Later, because closing may take this document away.
  on("cancel", [this] { runtime::post(work_.close); });
  model_ = data.GetModelHandle();
  runtime_.addStyle("rcss/uninstall.rcss");
  runtime_.loadShell("rml/uninstall.rml");
  looking_ = runtime::background<OwnFiles>([look = work_.look](const std::atomic<bool>&) { return look(); },
                                           [this](OwnFiles files) { describe(files); });
}

UninstallScreen::~UninstallScreen() { runtime_.context().RemoveDataModel("uninstall"); }

void UninstallScreen::describe(const OwnFiles& files)
{
  for (const std::string& folder : files.folders)
    places_ += (places_.empty() ? "" : &folder == &files.folders.back() ? " and " : ", ") + folder;
  if (files.videos)
    clips_ = (files.videos == 1 ? "1 clip" : services::withThousands(files.videos) + " clips") + " (" + bytesShort(files.videoBytes) + ")";
  if (files.elsewhere)
    elsewhere_ = (files.elsewhere == 1 ? "1 exported video" : services::withThousands(files.elsewhere) + " exported videos") +
                 " in other folders of yours " + (files.elsewhere == 1 ? "stays." : "stay.");
  if (files.unreadable)
    elsewhere_ = "The library is damaged. Clips outside these folders stay.";
  model_.DirtyAllVariables();
}

void UninstallScreen::start()
{
  working_ = true;
  problem_.clear();
  model_.DirtyAllVariables();
  job_ = runtime::background<Outcome>(
      [work = work_, keep = skipFiles_ ? Keep::Everything : keepOf(keep_), askPriority = !skipPriority_](const std::atomic<bool>&) {
        Outcome outcome;
        if (outcome.text = work.obstacle(); !outcome.text.empty())
          outcome.step = Step::Obstacle;
        else if (askPriority && !work.removePriority())
          outcome.step = Step::Priority;
        else if (outcome.left = work.remove(keep); !outcome.left.empty())
          outcome.step = Step::Files;
        else if (!work.uninstall())
          outcome.step = Step::Program;
        return outcome;
      },
      [this](const Outcome& outcome) { finished(outcome); });
}

void UninstallScreen::finished(const Outcome& outcome)
{
  stopped_ = outcome.step;
  switch (outcome.step) {
  case Step::Done:
    return runtime::post(work_.close); // `working_` stays: nothing can be pressed any more
  case Step::Obstacle:
    problem_ = "Shard cannot be uninstalled yet";
    problemText_ = outcome.text;
    break;
  case Step::Priority:
    problem_ = "Recording priority is still set up";
    problemText_ = "Only an administrator can remove it. Try again and allow it, or go on without.";
    break;
  case Step::Files:
    problem_ = "Some files were not deleted";
    problemText_ = "Another program may be using them. Close it and try again, or go on without.";
    break;
  case Step::Program:
    problem_ = "The uninstaller did not start";
    problemText_ = "Its file may be missing. Install Shard again, then uninstall it.";
    break;
  }
  working_ = false;
  canSkip_ = outcome.step == Step::Priority || outcome.step == Step::Files;
  left_ = outcome.left;
  if (left_.size() > kShownFiles) {
    const size_t more = left_.size() - kShownFiles;
    left_.resize(kShownFiles);
    left_.push_back("and " + services::withThousands(static_cast<int64_t>(more)) + " more");
  }
  model_.DirtyAllVariables();
}

} // namespace shard::ui::app

namespace shard::ui {

int uninstallApp()
{
  const auto location = update::locateInstallation(update::currentExecutable());
  if (!location || location->portable) {
    std::fprintf(stderr, "shard: this copy was not installed; delete its folder to remove it\n");
    return 2;
  }
  const std::string appDir = services::fromPath(location->binaries), data = services::chooseUserData(appDir).folder;

  Runtime* shown = nullptr;
  const auto instance = platform::SingleInstance::claim(data, {"--uninstall"}, [&shown](std::vector<std::string>) {
    runtime::post([&shown] {
      if (shown)
        shown->window()->show(true);
    });
  });
  if (!instance) // the running Shard closes and starts this again
    return 0;

  RuntimeOptions options;
  options.windowWidth = 720;
  options.windowHeight = 560;
  std::string error;
  const auto runtime = Runtime::create(options, error);
  if (!runtime) {
    std::fprintf(stderr, "shard: %s\n", error.c_str());
    return 1;
  }
  registerWidgets(*runtime);
  for (const char* sheet : {"tokens", "base", "shell"})
    runtime->addStyle(std::string("rcss/") + sheet + ".rcss");

  app::UninstallWork work;
  work.look = [data] { return services::findOwnFiles(data); };
  work.obstacle = [location]() -> std::string {
    if (update::hookInUse(*location))
      return "A game still uses Shard's capture. Close the game, then try again.";
    return {};
  };
  work.removePriority = [data, appDir] {
    const auto settings = services::readTextFile(services::joinPath(data, "settings.json"), 16 << 20);
    return !settings || !contract::loadSettingsText(*settings).app.recordingPriority ||
           services::removeRecordingPriority(services::findCore(appDir, data));
  };
  work.remove = [data](services::Keep keep) { return services::removeOwnFiles(data, keep); };
  work.uninstall = [location] { return update::startUninstaller(*location); };
  work.close = [&runtime] { runtime->quit(); };
  app::UninstallScreen screen(*runtime, std::move(work));
  // Deleting goes on to its end.
  runtime->onCloseRequest([&screen] { return !screen.working(); });
  shown = runtime.get();
  const int code = runtime->run();
  shown = nullptr;
  return code;
}

} // namespace shard::ui

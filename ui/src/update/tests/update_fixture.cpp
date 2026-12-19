// A program without a window that updates itself through the same service as
// Shard. scripts/test-update-roundtrip.ps1 packages it in two versions, puts
// it into a temporary folder and drives it from outside.
//
// SHARD_UPDATE_FIXTURE_DATA names its user data folder. It is inherited by
// the updater and by the version started afterwards. Every start appends a
// line to launches.txt there, and the last state is written to state.json.
//
//   fixture [--update-feed <feed>] [--do check,download,install,schedule] [--check-updater]
#include "update/installer_hooks.h"
#include "update/update_service.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>

namespace fs = std::filesystem;
using namespace shard::update;

namespace {

fs::path dataFolder()
{
#ifdef _WIN32
  const wchar_t* value = _wgetenv(L"SHARD_UPDATE_FIXTURE_DATA");
#else
  const char* value = std::getenv("SHARD_UPDATE_FIXTURE_DATA");
#endif
  return value ? fs::path(value) : fs::path();
}

bool settled(const std::string& status)
{
  return status != "checking" && status != "downloading" && status != "installing";
}

} // namespace

int main(int argc, char** argv)
{
  runInstallerHooks();
  const fs::path data = dataFolder();
  if (data.empty()) {
    std::fputs("SHARD_UPDATE_FIXTURE_DATA is not set\n", stderr);
    return 2;
  }

  ServiceSettings settings;
  settings.userData = data;
  settings.buildVersion = "0.0.0";
  const std::vector<std::string> arguments(argv + 1, argv + argc);
  settings.updateFeed = developerFeedArgument(arguments);
  if (!settings.updateFeed) {
    std::fputs("--update-feed is required: this program must never ask GitHub\n", stderr);
    return 2;
  }

  std::string steps;
  bool checkUpdater = false;
  for (size_t i = 0; i < arguments.size(); ++i) {
    if (arguments[i] == "--do" && i + 1 < arguments.size())
      steps = arguments[i + 1];
    else if (arguments[i] == "--check-updater")
      checkUpdater = true;
  }

  std::atomic<bool> quit{false};
  ShellHooks shell;
  shell.quit = [&] { quit = true; };
  const auto service = openUpdateService(settings, shell);

  const auto finish = [&](const char* how) {
    const auto state = service->state();
    std::ofstream(data / "state.json") << toJson(state).dump();
    std::ofstream(data / "launches.txt", std::ios::app)
        << state.currentVersion << ' ' << state.mode << ' ' << how << ' ' << state.status << '\n';
    service->stop();
    return 0;
  };
  if (service->beforeLaunch())
    return finish("startup-install");
  if (checkUpdater) {
    std::string report;
    const bool connected = updaterConnected(report);
    std::fputs(report.c_str(), stdout);
    return connected ? 0 : 3;
  }

  std::istringstream list(steps);
  for (std::string step; std::getline(list, step, ',');) {
    if (step == "check")
      service->check();
    else if (step == "download")
      service->download();
    else if (step == "install")
      service->install();
    else if (step == "schedule")
      service->schedule();
    else
      return 2;
    // The action starts on another thread; wait until it was taken up and done.
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    for (int i = 0; i < 1200 && !quit && !settled(service->state().status); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (quit)
      break;
  }
  return finish(quit ? "install" : "normal");
}

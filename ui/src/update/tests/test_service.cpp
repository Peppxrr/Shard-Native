// Startup handling, schedule and threads, with a fake backend and short times.
#include "update/update_service.h"
#include "update/update_view.h"
#include "update_tests.h"

#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

using namespace updatetest;
using namespace std::chrono_literals;
using namespace shard::update;
using shardtest::readFile;
using shardtest::TempDir;
using shardtest::writeFile;

namespace {

bool waitFor(const std::function<bool()>& condition, std::chrono::milliseconds limit = 5s)
{
  const auto end = std::chrono::steady_clock::now() + limit;
  while (!condition()) {
    if (std::chrono::steady_clock::now() > end)
      return false;
    std::this_thread::sleep_for(2ms);
  }
  return true;
}

Activity exporting()
{
  Activity activity;
  activity.exporting = true;
  return activity;
}
Activity recording()
{
  Activity activity;
  activity.recording = true;
  return activity;
}
Activity playing()
{
  Activity activity;
  activity.gameRunning = true;
  return activity;
}

struct Service {
  TempDir data{"shard-update-"};
  FakeBackend* backend = nullptr;
  std::mutex mutex;
  Activity activity;
  bool hookInUse = false;
  std::atomic<int> quits{0}, prepared{0}, shown{0};
  std::vector<std::string> statuses;
  std::unique_ptr<UpdateService> service;

  void preferences(const std::function<void(UpdatePreferences&)>& change)
  {
    UpdatePreferencesFile(data.path / "updates.json").update(change);
  }
  UpdatePreferences saved() const { return UpdatePreferencesFile(data.path / "updates.json").value(); }
  std::string log() const { return readFile(data.path / "logs" / "updates.log"); }
  void setActivity(const Activity& next)
  {
    std::lock_guard lock(mutex);
    activity = next;
  }

  UpdateService& start(const UpdateTiming& timing = {}, const std::string& mode = "installed",
                       const std::function<void(FakeBackend&)>& change = {})
  {
    auto fake = std::make_unique<FakeBackend>();
    backend = fake.get();
    if (change)
      change(*fake);
    UpdateService::Options o;
    o.userData = data.path;
    o.currentVersion = "0.2.0";
    o.mode = mode;
    o.backend = std::move(fake);
    o.timing = timing;
    o.installerLog = data.path / "velopack.log";
    o.hookInUse = [this] { return hookInUse; };
    o.developerFeed = "C:\\feed";
    o.shell.activity = [this] {
      std::lock_guard lock(mutex);
      return activity;
    };
    o.shell.prepareInstall = [this] { return ++prepared, std::optional<std::string>(); };
    o.shell.quit = [this] { ++quits; };
    service = std::make_unique<UpdateService>(std::move(o));
    return *service;
  }
  StartupView view()
  {
    return {[this] { ++shown; }, [this](const std::string& text) { statuses.push_back(text); }, [] {}};
  }
};

void startup()
{
  {
    Service s; // an ordinary launch does not wait for the network
    CHECK(!s.start().beforeLaunch(s.view()));
    CHECK_EQ(s.backend->checks.load(), 0);
    CHECK_EQ(s.shown.load(), 0);
    CHECK(s.log().find("Starting Shard 0.2.0 (installed)") != std::string::npos);
  }
  {
    Service s; // scheduled and confirmed
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; });
    s.start();
    CHECK(s.service->beforeLaunch(s.view()));
    CHECK_EQ(s.backend->installs.load(), 1);
    CHECK_EQ(s.shown.load(), 1);
    CHECK_EQ(s.prepared.load(), 1);
    CHECK_EQ(s.quits.load(), 0); // the return value already says so
    CHECK(!s.statuses.empty() && s.statuses.front() == "Preparing your update…");
    CHECK(!s.saved().scheduledVersion);
    CHECK_EQ(s.saved().attemptedVersion.value_or(""), std::string("0.2.1"));
  }
  {
    Service s; // offline: open normally, keep the choice for the next time
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; });
    s.start({}, "installed", [](FakeBackend& b) {
      b.onCheck = []() -> std::optional<ReleaseInfo> { throw std::runtime_error("offline"); };
    });
    CHECK(!s.service->beforeLaunch(s.view()));
    CHECK_EQ(s.backend->installs.load(), 0);
    CHECK_EQ(s.saved().scheduledVersion.value_or(""), std::string("0.2.1"));
    CHECK_EQ(s.service->state().status, std::string("idle"));
  }
  {
    Service s; // the feed offers another version than the scheduled one
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; });
    s.start({}, "installed", [](FakeBackend& b) {
      b.onCheck = [] { return std::optional<ReleaseInfo>(ReleaseInfo{"0.2.2", ""}); };
    });
    CHECK(!s.service->beforeLaunch(s.view()));
    CHECK_EQ(s.backend->downloads + s.backend->installs, 0);
  }
  {
    Service s; // an answer after the limit is shown, never installed
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; });
    UpdateTiming timing;
    timing.startupLimit = 60ms;
    std::promise<void> answer;
    s.start(timing, "installed", [&](FakeBackend& b) {
      b.onCheck = [&] {
        answer.get_future().wait();
        return std::optional<ReleaseInfo>(ReleaseInfo{"0.2.1", ""});
      };
    });
    const auto begin = std::chrono::steady_clock::now();
    CHECK(!s.service->beforeLaunch(s.view()));
    CHECK(std::chrono::steady_clock::now() - begin < 2s);
    answer.set_value();
    CHECK(waitFor([&] { return s.service->state().status == "available"; }));
    s.service->stop();
    CHECK_EQ(s.backend->downloads + s.backend->installs, 0);
    CHECK_EQ(s.saved().scheduledVersion.value_or(""), std::string("0.2.1"));
  }
  {
    Service s; // damaged download: needs a decision of the user
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; });
    s.start({}, "installed", [](FakeBackend& b) { b.onVerify = [](const std::string&) { return false; }; });
    CHECK(!s.service->beforeLaunch(s.view()));
    CHECK_EQ(s.backend->downloads + s.backend->installs, 0);
    CHECK(!s.saved().scheduledVersion);
    CHECK_EQ(s.service->state().status, std::string("available"));
  }
  {
    Service s; // a game would keep Windows from replacing the files
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; });
    s.hookInUse = true;
    CHECK(!s.start().beforeLaunch(s.view()));
    CHECK_EQ(s.backend->checks + s.backend->installs + s.shown, 0);
    CHECK(s.service->state().message.value_or("").find("a running game still uses") != std::string::npos);
    CHECK_EQ(s.saved().scheduledVersion.value_or(""), std::string("0.2.1"));
    s.hookInUse = false;
    CHECK(s.start().beforeLaunch(s.view()));
    CHECK_EQ(s.backend->installs.load(), 1);
  }
  {
    Service s; // the user already got the version some other way
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.0"; });
    CHECK(!s.start().beforeLaunch(s.view()));
    CHECK_EQ(s.backend->checks.load(), 0);
    CHECK(!s.saved().scheduledVersion);
  }
  {
    Service s; // a build without a package never installs anything
    s.preferences([](UpdatePreferences& p) { p.scheduledVersion = "0.2.1"; });
    CHECK(!s.start({}, "disabled").beforeLaunch(s.view()));
    CHECK_EQ(s.backend->checks.load(), 0);
  }
}

void previousAttempt()
{
  {
    Service s;
    s.preferences([](UpdatePreferences& p) {
      p.attemptedVersion = "0.2.0";
      p.downloaded = DownloadedPackage{"0.2.0", "Shard-0.2.0-full.nupkg", std::string(64, 'a')};
    });
    CHECK(!s.start().beforeLaunch());
    CHECK(s.log().find("Update 0.2.0 installed successfully") != std::string::npos);
    CHECK(!s.saved().attemptedVersion);
    CHECK(!s.saved().downloaded);
  }
  {
    Service s;
    s.preferences([](UpdatePreferences& p) { p.attemptedVersion = "0.2.1"; });
    writeFile(s.data.path / "velopack.log", std::string(9000, 'x') + "\nthe reason\n");
    CHECK(!s.start().beforeLaunch());
    CHECK_EQ(s.backend->checks + s.backend->installs, 0); // no second try by itself
    CHECK(s.log().find("Previous installation of 0.2.1 did not complete") != std::string::npos);
    CHECK(s.log().find("the reason") != std::string::npos);
    CHECK(s.log().find("xxxxxxxxxx") == std::string::npos);
    CHECK(!s.saved().attemptedVersion);

    // The user hears about it, and the check after the start does not hide it.
    const auto failed = s.service->state();
    CHECK(failed.status == "error" && failed.retry == "install" && failed.version == "0.2.1");
    CHECK(failed.message.value_or("").find("Shard 0.2.1 could not be installed. Close running games") == 0);
    const auto view = updateView(*s.service, [](double) { return std::string(); });
    CHECK_EQ(view.buttons.size(), size_t(3));
    CHECK(view.buttons.front().action == UpdateAction::Install && view.buttons.back().action == UpdateAction::OpenRelease);
    CHECK(view.schedule.find("Developer update feed: C:\\feed") == 0);
    s.service->startChecks();
    std::this_thread::sleep_for(30ms);
    CHECK_EQ(s.backend->checks.load(), 0);
    CHECK_EQ(s.service->state().status, std::string("error"));

    // Trying again asks the feed first and uses the package that is there.
    s.service->install();
    CHECK(waitFor([&] { return s.quits == 1; }));
    CHECK_EQ(s.backend->checks.load(), 1);
    CHECK_EQ(s.backend->installs.load(), 1);
    CHECK_EQ(s.saved().attemptedVersion.value_or(""), std::string("0.2.1"));
  }
  const auto failedBefore = [](Service& s, const std::function<void(FakeBackend&)>& change) -> UpdateService& {
    s.preferences([](UpdatePreferences& p) { p.attemptedVersion = "0.2.1"; });
    CHECK(!s.start({}, "installed", change).beforeLaunch());
    return *s.service;
  };
  {
    Service s; // withdrawn meanwhile
    failedBefore(s, [](FakeBackend& b) { b.onCheck = [] { return std::optional<ReleaseInfo>(); }; }).install();
    CHECK(waitFor([&] { return s.service->state().status == "up-to-date"; }));
    CHECK_EQ(s.backend->installs.load(), 0);
  }
  {
    Service s; // the package is gone: only offered, nothing is downloaded without a click
    failedBefore(s, [](FakeBackend& b) { b.onVerify = [](const std::string&) { return false; }; }).install();
    CHECK(waitFor([&] { return s.service->state().status == "available"; }));
    s.service->stop();
    CHECK_EQ(s.backend->downloads + s.backend->installs, 0);
  }
  {
    Service s; // for the next launch, which starts without the old game
    failedBefore(s, {}).schedule();
    CHECK_EQ(s.saved().scheduledVersion.value_or(""), std::string("0.2.1"));
    CHECK_EQ(s.service->state().status, std::string("downloaded"));
    CHECK(s.start().beforeLaunch());
    CHECK_EQ(s.backend->installs.load(), 1);
  }
}

void schedule()
{
  UpdateTiming timing;
  timing.checkInterval = 40ms;
  timing.deferral = 5ms;
  Service s;
  s.setActivity(playing());
  s.start(timing);
  s.service->startChecks();
  s.service->startChecks();
  std::this_thread::sleep_for(60ms);
  CHECK_EQ(s.backend->checks.load(), 0); // not while a game runs
  s.setActivity({});
  CHECK(waitFor([&] { return s.backend->checks >= 3; }));
  s.service->stop();
  const int checks = s.backend->checks;
  std::this_thread::sleep_for(60ms);
  CHECK_EQ(s.backend->checks.load(), checks);

  Service daily;
  daily.start();
  daily.service->startChecks();
  CHECK(waitFor([&] { return daily.backend->checks == 1; }));
  std::this_thread::sleep_for(30ms);
  CHECK_EQ(daily.backend->checks.load(), 1); // the next one is 12 hours away
}

void actions()
{
  Service s;
  std::promise<void> finish;
  std::shared_future<void> finished = finish.get_future().share();
  s.start({}, "installed", [&](FakeBackend& b) { b.onDownload = [=](const DownloadObserver&) { finished.wait(); }; });
  s.service->check();
  CHECK(waitFor([&] { return s.service->state().status == "available"; }));
  // Clicking on while the download runs queues nothing for later.
  CHECK(waitFor([&] { return s.service->download(), s.service->state().status == "downloading"; }));
  s.service->download();
  s.service->check();
  s.service->install();
  finish.set_value();
  CHECK(waitFor([&] { return s.service->state().status == "downloaded"; }));
  std::this_thread::sleep_for(20ms);
  CHECK_EQ(s.backend->downloads.load(), 1);
  CHECK_EQ(s.backend->checks.load(), 1);
  CHECK_EQ(s.backend->installs.load(), 0);

  for (const Activity& busy : {exporting(), recording(), playing()}) {
    s.setActivity(busy);
    const std::string reason = restartBlocker(busy).value_or("");
    CHECK(!reason.empty());
    CHECK(waitFor([&] { return s.service->install(), s.service->state().message == reason; }));
    CHECK(waitFor([&] { return s.service->state().status == "downloaded"; }));
  }
  std::this_thread::sleep_for(20ms);
  CHECK_EQ(s.prepared.load(), 0); // capture keeps running
  CHECK_EQ(s.backend->installs.load(), 0);
  s.setActivity({});
  CHECK(waitFor([&] { return s.service->install(), s.quits == 1; }));
  CHECK_EQ(s.backend->installs.load(), 1);
  CHECK_EQ(s.saved().attemptedVersion.value_or(""), std::string("0.2.1"));
  CHECK(!s.saved().scheduledVersion);

  Service closing; // closing Shard ends a running download
  closing.start({}, "installed", [&](FakeBackend& b) {
    b.onDownload = [&b](const DownloadObserver&) {
      while (!b.cancels)
        std::this_thread::sleep_for(1ms);
      throw std::runtime_error("cancelled");
    };
  });
  closing.service->check();
  CHECK(waitFor([&] { return closing.service->state().status == "available"; }));
  CHECK(waitFor([&] { return closing.service->download(), closing.service->state().status == "downloading"; }));
  closing.service->stop();
  CHECK_EQ(closing.service->state().status, std::string("error"));
  closing.service->check(); // harmless afterwards

  Service full; // the choice cannot be saved
  full.start();
  full.service->check();
  CHECK(waitFor([&] { return full.service->state().status == "available"; }));
  std::filesystem::create_directories(full.data.path / "updates.json.tmp"); // blocks writing
  full.service->dismiss();
  CHECK(full.service->state().message.value_or("").find("Could not save your choice") == 0);
  CHECK(!full.service->state().dismissed.value_or(false));
}

void developmentBuild()
{
  // This test program itself was not installed.
  const TempDir dir("shard-update-");
  ServiceSettings settings;
  settings.userData = dir.path;
  settings.buildVersion = "9.9.9";
  std::string report;
  CHECK(!updaterConnected(report));
  CHECK(report.find("has not opened it") != std::string::npos);
  auto service = openUpdateService(settings, {});
  CHECK(!service->beforeLaunch());
  CHECK(!updaterConnected(report)); // updates are off
  CHECK(report.find("version 9.9.9, Updates are disabled in development builds.") != std::string::npos);
  CHECK(report.find("beforeLaunch: called") != std::string::npos);
  service->startChecks();
  service->check();
  CHECK_EQ(service->state().status, std::string("disabled"));
  CHECK_EQ(service->state().currentVersion, std::string("9.9.9"));
  CHECK_EQ(service->state().message.value_or(""), std::string("Updates are disabled in development builds."));
  service.reset();
  updaterConnected(report);
  CHECK(report.find("has not opened it") != std::string::npos);
}

} // namespace

void updatetest::runServiceTests()
{
  startup();
  previousAttempt();
  schedule();
  actions();
  developmentBuild();
}

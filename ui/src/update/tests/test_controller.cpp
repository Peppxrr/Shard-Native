// The state machine, ported case by case from the Electron app's updater test.
#include "update_tests.h"

#include <memory>
#include <stdexcept>
#include <thread>

using namespace updatetest;
using shard::update::UpdateChoices;
using shard::update::UpdateController;
using shard::update::UpdateError;

namespace {

struct Fixture {
  FakeBackend backend;
  std::vector<UpdateState> states;
  std::vector<std::string> urls, logs, order;
  UpdateChoices saved;
  int prepared = 0, failures = 0, quits = 0;
  std::unique_ptr<UpdateController> controller;

  explicit Fixture(const std::string& mode = "installed",
                   const std::function<void(UpdateController::Options&)>& change = {})
  {
    UpdateController::Options o;
    o.currentVersion = "0.2.0";
    o.mode = mode;
    o.backend = mode == "disabled" ? nullptr : &backend;
    o.publish = [this](const UpdateState& s) { states.push_back(s); };
    o.prepareInstall = [this]() -> std::optional<std::string> {
      ++prepared;
      order.push_back("core stopped");
      return std::nullopt;
    };
    o.beforeInstall = [this] { order.push_back("persist"); };
    o.installFailed = [this] { ++failures; };
    o.quit = [this] {
      ++quits;
      order.push_back("quit");
    };
    o.openExternal = [this](const std::string& url) { urls.push_back(url); };
    o.saveChoices = [this](const UpdateChoices& c) { saved = c; };
    o.log = [this](const std::string& m) { logs.push_back(m); };
    if (change)
      change(o);
    controller = std::make_unique<UpdateController>(std::move(o));
  }
  UpdateController* operator->() { return controller.get(); }
};

void ordinaryUpdate()
{
  Fixture f;
  CHECK_EQ(f->state().status, std::string("idle"));
  CHECK_EQ(f->state().currentVersion, std::string("0.2.0"));
  CHECK_EQ(f.backend.checks.load(), 0); // the service schedules checks
  f->download();
  f->install();
  CHECK_EQ(f.backend.downloads + f.backend.installs, 0); // out of order

  // A second check while one is running is the same check.
  f.backend.onCheck = [&]() -> std::optional<ReleaseInfo> {
    CHECK_EQ(f->check().status, std::string("checking"));
    f->download();
    return ReleaseInfo{"0.2.1", "<p>Fixed <b>capture</b>.</p>"};
  };
  f->check();
  CHECK_EQ(f.backend.checks.load(), 1);
  CHECK_EQ(f->state().status, std::string("available"));
  CHECK_EQ(f->state().version.value_or(""), std::string("0.2.1"));
  CHECK_EQ(f->state().releaseNotes.value_or(""), std::string("Fixed capture."));
  CHECK(f->state().lastCheckedAt.has_value());
  CHECK_EQ(f.backend.downloads.load(), 0); // never downloads by itself

  f.backend.onDownload = [&](const DownloadObserver& observer) {
    CHECK_EQ(f->state().downloadKind.value_or(""), std::string("changes"));
    observer.progress({45, 45, 100, 20});
    auto snapshot = f->state();
    CHECK_EQ(snapshot.progress->percent, 45.0);
    snapshot.progress->percent = 99;
    CHECK_EQ(f->state().progress->percent, 45.0); // snapshots are copies
    observer.progress({140, 140, 100, 20});
    CHECK_EQ(f->state().progress->percent, 100.0);
    observer.fullDownload();
    CHECK_EQ(f->state().downloadKind.value_or(""), std::string("full"));
    CHECK(!f->state().progress);
    f->download();
    f->check();
    f->install();
  };
  f->download();
  CHECK_EQ(f.backend.downloads.load(), 1);
  CHECK_EQ(f.backend.installs.load(), 0);
  CHECK_EQ(f->state().status, std::string("downloaded"));
  CHECK(!f->state().progress);

  f.backend.onInstall = [&] { f.order.push_back("installer"); };
  f->install();
  f->install();
  CHECK_EQ(f.backend.installs.load(), 1);
  CHECK_EQ(f.prepared, 1);
  CHECK_EQ(f.quits, 1);
  CHECK_EQ(f->state().status, std::string("installing"));
  CHECK(f.order == (std::vector<std::string>{"core stopped", "persist", "installer", "quit"}));
  for (size_t i = 1; i < f.states.size(); ++i)
    CHECK(f.states[i].revision > f.states[i - 1].revision);
}

void portableAndDisabled()
{
  Fixture portable("portable"); // updates in place like an installed copy
  portable->check();
  portable->download();
  portable->install();
  CHECK_EQ(portable->state().status, std::string("installing"));
  CHECK_EQ(portable.backend.downloads + portable.backend.installs, 2);

  Fixture links("portable");
  links->check();
  links->openRelease();
  CHECK_EQ(links.urls.back(), std::string("https://github.com/Peppxrr/Shard-Native/releases/tag/v0.2.1"));
  for (const char* version : {"https://evil.test", "0.2.1-test", "0.2.1/../../evil", ""}) {
    links.backend.onCheck = [=] { return std::optional<ReleaseInfo>(ReleaseInfo{version, ""}); };
    links->check();
    links->openRelease();
    CHECK_EQ(links.urls.back(), std::string("https://github.com/Peppxrr/Shard-Native/releases/latest"));
  }

  Fixture noBrowser("installed", [](UpdateController::Options& o) {
    o.openExternal = [](const std::string&) { throw std::runtime_error("no browser"); };
  });
  noBrowser->openRelease();
  CHECK(noBrowser->state().message.value_or("").find("Could not open your browser") == 0);

  Fixture disabled("disabled", [](UpdateController::Options& o) { o.disabledMessage = "Updates are disabled."; });
  disabled->check();
  disabled->download();
  disabled->install();
  CHECK_EQ(disabled->state().status, std::string("disabled"));
  CHECK_EQ(disabled->state().message.value_or(""), std::string("Updates are disabled."));
  CHECK_EQ(disabled.backend.checks.load(), 0);
}

void failuresAndRetries()
{
  Fixture f;
  f.backend.onCheck = []() -> std::optional<ReleaseInfo> {
    throw UpdateError("private stack path", UpdateError::Code::FeedMissing);
  };
  f->check();
  CHECK_EQ(f->state().status, std::string("error"));
  CHECK_EQ(f->state().retry.value_or(""), std::string("check"));
  CHECK(f->state().message->find("does not include update information") != std::string::npos);
  CHECK(toJson(f->state()).dump().find("private stack") == std::string::npos);
  CHECK(f.logs.back().find("private stack") != std::string::npos);
  f.backend.onCheck = []() -> std::optional<ReleaseInfo> { throw std::runtime_error("offline"); };
  f->check();
  CHECK(f->state().message->find("Could not check for updates") == 0);
  f.backend.onCheck = []() -> std::optional<ReleaseInfo> { return std::nullopt; };
  f->check();
  CHECK_EQ(f->state().status, std::string("up-to-date"));
  CHECK(!f->state().version);
  f.backend.onCheck = [] { return std::optional<ReleaseInfo>(ReleaseInfo{"0.2.1", ""}); };
  f->check();

  f.backend.onDownload = [](const DownloadObserver&) { throw std::runtime_error("offline"); };
  f->download();
  CHECK_EQ(f->state().retry.value_or(""), std::string("download"));
  CHECK_EQ(f->state().version.value_or(""), std::string("0.2.1"));
  f->check();
  CHECK_EQ(f->state().status, std::string("error")); // a check does not hide the failed download
  f.backend.onDownload = [](const DownloadObserver&) {};
  f->download();
  CHECK_EQ(f->state().status, std::string("downloaded"));

  // The app is usable again before the failure is shown, and can retry.
  f.backend.onInstall = [] { throw UpdateError("spawn failed"); };
  f->install();
  CHECK_EQ(f->state().retry.value_or(""), std::string("install"));
  CHECK_EQ(f.failures, 1);
  CHECK_EQ(f.quits, 0);
  f.backend.onInstall = [] {};
  f->install();
  CHECK_EQ(f->state().status, std::string("installing"));
  CHECK_EQ(f.failures, 1);
  CHECK_EQ(f.quits, 1);

  // Trying to install a damaged package again can never work.
  Fixture damaged;
  damaged->check();
  damaged->download();
  damaged.backend.onInstall = [] { throw UpdateError("changed", UpdateError::Code::PackageDamaged); };
  damaged->install();
  CHECK_EQ(damaged->state().retry.value_or(""), std::string("download"));
  damaged->download();
  CHECK_EQ(damaged->state().status, std::string("downloaded"));

  // Preparation itself fails: no installer, services restored, even when the
  // recovery has a problem of its own.
  Fixture core("installed", [](UpdateController::Options& o) {
    o.prepareInstall = []() -> std::optional<std::string> { throw std::runtime_error("core timeout"); };
    o.installFailed = [] { throw std::runtime_error("recovery failed"); };
  });
  core->check();
  core->download();
  core->install();
  CHECK_EQ(core.backend.installs.load(), 0);
  CHECK_EQ(core->state().retry.value_or(""), std::string("install"));
}

void busyAndChoices()
{
  Fixture busy("installed", [](UpdateController::Options& o) {
    o.prepareInstall = [] { return std::optional<std::string>("Stop your recording first."); };
  });
  busy->check();
  busy->download();
  busy->install();
  CHECK_EQ(busy->state().status, std::string("downloaded"));
  CHECK_EQ(busy.backend.installs + busy.failures + busy.quits, 0);
  CHECK(busy->state().message->find("recording") != std::string::npos);

  Fixture f;
  f->schedule();
  CHECK(!f.saved.scheduledVersion); // not before the download
  f->check();
  f->download();
  f->schedule();
  f->dismiss();
  CHECK_EQ(f.saved.scheduledVersion.value_or(""), std::string("0.2.1"));
  CHECK_EQ(f->state().dismissed.value_or(false), true);
  CHECK_EQ(f->state().installOnNextLaunch.value_or(false), true);

  const UpdateChoices choices = f.saved;
  Fixture resumed("installed", [&](UpdateController::Options& o) { o.choices = choices; });
  resumed->check();
  CHECK_EQ(resumed->state().installOnNextLaunch.value_or(false), true);
  CHECK_EQ(resumed->state().dismissed.value_or(false), true);
  resumed->download();
  std::optional<std::string> whenStarted = "unset";
  resumed.backend.onInstall = [&] { whenStarted = resumed.saved.scheduledVersion; };
  resumed->install();
  CHECK(!whenStarted); // consumed before the installer runs, so it cannot loop
  CHECK_EQ(resumed.saved.dismissedVersion.value_or(""), std::string("0.2.1"));

  Fixture cancel("installed", [](UpdateController::Options& o) { o.choices.scheduledVersion = "0.2.1"; });
  cancel.saved.scheduledVersion = "0.2.1";
  cancel->unschedule();
  CHECK(!cancel.saved.scheduledVersion);
  CHECK_EQ(cancel->state().installOnNextLaunch.value_or(true), false);

  Fixture newer("installed", [](UpdateController::Options& o) { o.choices.dismissedVersion = "0.2.0"; });
  newer->check();
  CHECK_EQ(newer->state().dismissed.value_or(true), false); // dismissing is per version
  newer.backend.onCheck = []() -> std::optional<ReleaseInfo> { throw std::runtime_error("offline"); };
  newer->check(true);
  CHECK_EQ(newer->state().status, std::string("available")); // quiet, and nothing lost
  CHECK_EQ(newer->state().version.value_or(""), std::string("0.2.1"));
  CHECK(newer->state().lastCheckedAt.has_value());

  Fixture full("installed", [](UpdateController::Options& o) {
    o.saveChoices = [](const UpdateChoices&) { throw std::runtime_error("disk full"); };
  });
  full->check();
  full->download();
  CHECK_THROWS_MSG(full->schedule(), "disk full");
  CHECK(!full->state().installOnNextLaunch.value_or(false));
  full->install(); // preferences cannot be saved: the installer must not start
  CHECK_EQ(full.backend.installs.load(), 0);
  CHECK_EQ(full->state().retry.value_or(""), std::string("install"));
}

void releaseNotes()
{
  using shard::update::plainReleaseNotes;
  CHECK_EQ(plainReleaseNotes("<h2>0.2.1</h2>\n<script>x</script>\n- a < b"), std::string("0.2.1\nx\n- a < b"));
  CHECK_EQ(plainReleaseNotes(std::string(20000, 'x')).size(), size_t(12000));
  std::string umlauts;
  for (int i = 0; i < 7000; ++i)
    umlauts += "\xC3\xA4";
  CHECK_EQ(plainReleaseNotes("a" + umlauts).size(), size_t(11999)); // no half character
  CHECK_EQ(plainReleaseNotes(umlauts).size(), size_t(12000));
}

} // namespace

void updatetest::runControllerTests()
{
  ordinaryUpdate();
  portableAndDisabled();
  failuresAndRetries();
  busyAndChoices();
  releaseNotes();
}

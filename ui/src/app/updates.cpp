#include "app/updates.h"

#include "app/app.h"
#include "app/pages/settings/sources.h"
#include "platform/startup_notice.h"
#include "runtime/runtime.h"
#include "runtime/tasks.h"
#include "services/real_services.h"
#include "services/text.h"
#include "update/update_service.h"

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>

namespace shard::ui::app {

namespace {

using namespace std::chrono_literals;

// What the pages see. It may live longer than the updater.
class Source final : public settings::UpdateSource {
public:
  explicit Source(update::UpdateService& service) : service_(&service), state_(service.state()) {}
  const contract::UpdateState& state() const override { return state_; }
  std::string developerFeed() const override { return service_ ? service_->developerFeed() : std::string(); }
  void perform(update::UpdateAction action) override
  {
    if (service_)
      update::perform(*service_, action);
  }
  void dismiss() override
  {
    if (service_)
      service_->dismiss();
  }
  void show(const contract::UpdateState& state)
  {
    state_ = state;
    changed.emit(state_);
  }
  void close() { service_ = nullptr; }

private:
  update::UpdateService* service_;
  contract::UpdateState state_;
};

struct Updater {
  std::unique_ptr<update::UpdateService> service;
  Source* source = nullptr; // owned by the Settings page's sources
  Runtime* runtime = nullptr;
  std::function<void()> relaunch;
  std::vector<services::Subscription> subscriptions;

  // Read by the updater's thread.
  std::atomic<bool> recording{false}, playing{false}, closing{false};
};
Updater g_updater;

void readActivity()
{
  const auto& capture = services().capture().status();
  g_updater.recording = capture.recording;
  g_updater.playing = capture.subject.kind != "none" && capture.subject.kind != "monitor";
}

// An export is not listed: it belongs to a page, and the router asks about it.
update::Activity activity() { return {.recording = g_updater.recording, .gameRunning = g_updater.playing}; }

// On the updater's thread: ends capture and closes the library, or says why
// not. The answer comes from the UI thread.
std::optional<std::string> prepareInstall()
{
  using Answer = std::optional<std::string>;
  const auto answer = std::make_shared<std::promise<Answer>>();
  auto waiting = answer->get_future();
  runtime::post([answer] {
    if (g_updater.closing || !g_updater.runtime)
      return answer->set_value("Shard is closing.");
    readActivity(); // something may have started since the click
    if (auto reason = update::restartBlocker(activity()))
      return answer->set_value(std::move(reason));
    // A page may ask about unsaved changes or a running export first. Agreeing
    // to it starts the installation again.
    const auto asked = std::make_shared<bool>(false);
    const bool leaves = g_updater.runtime->router().mayQuit([asked] {
      if (*asked && g_updater.service)
        update::perform(*g_updater.service, update::UpdateAction::Install);
    });
    *asked = !leaves;
    if (!leaves)
      return answer->set_value("Finish what is open in Shard first, then install the update.");
    services().shutdown([answer](const services::Status& ended) {
      if (ended)
        return answer->set_value(std::nullopt);
      // Its program file may still be in use. Everything has been stopped, so
      // this ends in installFailed().
      answer->set_exception(std::make_exception_ptr(std::runtime_error("the capture core did not stop: " + ended.error())));
    });
  });
  while (waiting.wait_for(50ms) != std::future_status::ready)
    if (g_updater.closing) // the UI thread waits for this one
      return "Shard is closing.";
  return waiting.get();
}

} // namespace

update::ShellHooks updateHooks()
{
  update::ShellHooks hooks;
  hooks.publish = [](const contract::UpdateState& state) {
    runtime::post([state] {
      if (g_updater.source)
        g_updater.source->show(state);
    });
  };
  hooks.console = [](const contract::DevConsoleLine& line) {
    runtime::post([line] {
      if (g_updater.runtime)
        services().diagnostics().addConsoleLine(line);
    });
  };
  hooks.activity = activity;
  hooks.prepareInstall = prepareInstall;
  // The services do not start twice, so Shard does.
  hooks.installFailed = [] {
    runtime::post([] {
      if (!g_updater.runtime)
        return;
      g_updater.relaunch();
      g_updater.runtime->quit();
    });
  };
  hooks.quit = [] {
    runtime::post([] {
      if (g_updater.runtime)
        g_updater.runtime->quit();
    });
  };
  hooks.openExternal = [](const std::string& url) {
    runtime::post([url] {
      if (g_updater.runtime)
        services().system().openUrl(url);
    });
  };
  return hooks;
}

bool openUpdates(const std::string& userData, const std::optional<std::string>& feed)
{
  g_updater.closing = false;
  g_updater.service = update::openUpdateService({services::toPath(userData), services::appVersion(), feed}, updateHooks());
  platform::StartupNotice notice;
  update::StartupView view;
  view.show = [&notice] { notice.show("Shard"); };
  view.status = [&notice](const std::string& text) { notice.setText(text); };
  view.pump = [&notice] { notice.pump(); };
  if (!g_updater.service->beforeLaunch(view))
    return true;
  g_updater.service.reset();
  return false;
}

void provideUpdates()
{
  if (!g_updater.service)
    return;
  auto source = std::make_unique<Source>(*g_updater.service);
  g_updater.source = source.get();
  settings::provide(std::unique_ptr<settings::UpdateSource>(std::move(source)));
}

void startUpdates(Runtime& runtime, std::function<void()> relaunch)
{
  if (!g_updater.service)
    return;
  g_updater.runtime = &runtime;
  g_updater.relaunch = std::move(relaunch);
  readActivity();
  g_updater.subscriptions.push_back(services().capture().changed.subscribe([](const auto&) { readActivity(); }));
  g_updater.service->startChecks();
}

void closeUpdates()
{
  g_updater.closing = true;
  g_updater.subscriptions.clear();
  g_updater.runtime = nullptr;
  if (g_updater.source)
    g_updater.source->close();
  g_updater.source = nullptr;
  g_updater.service.reset(); // waits for its thread
}

} // namespace shard::ui::app

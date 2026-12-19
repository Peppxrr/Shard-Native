#include "update_view.h"

#include "update_service.h"

#include <cmath>
#include <cstdio>

namespace shard::update {

namespace {

std::string megabytes(double bytes)
{
  char text[32];
  std::snprintf(text, sizeof text, "%.1f", bytes / 1048576);
  return text;
}

std::string title(const std::string& status)
{
  if (status == "checking")
    return "Checking for updates";
  if (status == "up-to-date")
    return "You\u2019re up to date";
  if (status == "available")
    return "A new version is available";
  if (status == "downloading")
    return "Getting your update ready";
  if (status == "downloaded")
    return "Ready when you are";
  if (status == "installing")
    return "Restarting to update";
  if (status == "error")
    return "Update needs attention";
  if (status == "disabled")
    return "Updates unavailable";
  return "Keep Shard up to date";
}

} // namespace

UpdateView updateView(const UpdateService& service, const std::function<std::string(double)>& time)
{
  return updateView(service.state(), time, service.developerFeed());
}

UpdateView updateView(const contract::UpdateState& state, const std::function<std::string(double)>& time,
                      const std::string& developerFeed)
{
  const std::string& status = state.status;
  const bool failed = status == "error";
  const auto retries = [&](const char* action) { return failed && state.retry == action; };
  const bool canInstall = status == "downloaded" || retries("install");

  UpdateView view;
  view.title = title(status);
  view.message = state.message.value_or("");
  view.error = failed;
  view.ready = status == "up-to-date" || canInstall;
  view.installedVersion = state.currentVersion;
  view.newVersion = state.version.value_or("");
  view.scheduled = state.installOnNextLaunch.value_or(false);
  view.releaseNotes = state.releaseNotes.value_or("");

  if (status == "downloading") {
    view.downloading = true;
    view.downloadTitle = state.downloadKind == "full" ? "Downloading full update" : "Downloading changes";
    if (state.progress) {
      view.percent = state.progress->percent;
      view.percentText = std::to_string(std::lround(view.percent)) + "%";
      view.amount = megabytes(state.progress->transferred) + " of " + megabytes(state.progress->total) + " MB";
      view.speed = megabytes(state.progress->bytesPerSecond) + " MB/s";
    } else {
      view.percentText = "Preparing\u2026";
      view.amount = "Checking your downloaded files";
    }
  }

  if (status == "idle" || status == "checking" || status == "up-to-date" || status == "disabled" || retries("check"))
    view.buttons.push_back({UpdateAction::Check, "Check for updates", false, status != "disabled", status == "checking"});
  if (status == "available" || retries("download"))
    view.buttons.push_back({UpdateAction::Download, "Download update", true});
  if (canInstall) {
    view.buttons.push_back({UpdateAction::Install, "Update & restart", true});
    if (view.scheduled)
      view.buttons.push_back({UpdateAction::Unschedule, "Cancel scheduled update"});
    else
      view.buttons.push_back({UpdateAction::Schedule, "Install on next launch"});
    view.hint = "Save your editor changes before restarting. Unsaved replay history will be cleared.";
  }
  if (failed || status == "disabled")
    view.buttons.push_back({UpdateAction::OpenRelease, "View GitHub release"});

  if (state.mode != "disabled") {
    view.schedule = "Checks at startup and every 12 hours";
    if (state.lastCheckedAt)
      view.schedule += " \u00b7 Last checked " + time(*state.lastCheckedAt);
    if (!developerFeed.empty())
      view.schedule = "Developer update feed: " + developerFeed + " \u00b7 " + view.schedule;
  }
  return view;
}

UpdateNotice updateNotice(const contract::UpdateState& state)
{
  UpdateNotice notice;
  const std::string& status = state.status;
  const bool failed = status == "error" && state.retry == "install";
  notice.visible = state.version && !state.version->empty() && !state.dismissed.value_or(false) &&
                   (status == "available" || status == "downloading" || status == "downloaded" || failed);
  if (!notice.visible)
    return notice;
  notice.ready = status == "downloaded";
  if (state.installOnNextLaunch.value_or(false))
    notice.label = "Updates on next launch";
  else if (failed)
    notice.label = "Update not installed";
  else if (notice.ready)
    notice.label = "Update ready";
  else
    notice.label = status == "downloading" ? "Downloading update" : "Update available";
  return notice;
}

void perform(UpdateService& service, UpdateAction action)
{
  switch (action) {
  case UpdateAction::Check: return service.check();
  case UpdateAction::Download: return service.download();
  case UpdateAction::Install: return service.install();
  case UpdateAction::Schedule: return service.schedule();
  case UpdateAction::Unschedule: return service.unschedule();
  case UpdateAction::OpenRelease: return service.openRelease();
  }
}

} // namespace shard::update

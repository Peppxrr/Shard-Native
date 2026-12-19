// The texts and buttons of the update notice and the Updates settings.
#include "update/update_view.h"
#include "update_tests.h"

using namespace shard::update;
using State = shard::contract::UpdateState;

namespace {

std::string timeOfDay(double ms) { return "t" + std::to_string(static_cast<long long>(ms)); }

State state(const std::string& status)
{
  State s;
  s.status = status;
  s.mode = "installed";
  s.currentVersion = "0.2.0";
  if (status != "idle" && status != "up-to-date" && status != "disabled")
    s.version = "0.2.1";
  return s;
}

std::string buttons(const State& s)
{
  std::string text;
  for (const UpdateButton& button : updateView(s, timeOfDay).buttons)
    text += (text.empty() ? "" : "|") + button.label + (button.primary ? "*" : "") + (button.enabled ? "" : "(off)") +
            (button.busy ? "(busy)" : "");
  return text;
}

} // namespace

void updatetest::runViewTests()
{
  const std::string check = "Check for updates";
  CHECK_EQ(buttons(state("idle")), check);
  CHECK_EQ(buttons(state("up-to-date")), check);
  CHECK_EQ(buttons(state("checking")), check + "(busy)");
  CHECK_EQ(buttons(state("disabled")), check + "(off)|View GitHub release"); // the way to a new version by hand
  CHECK_EQ(buttons(state("available")), std::string("Download update*"));
  CHECK_EQ(buttons(state("downloading")), std::string());
  CHECK_EQ(buttons(state("installing")), std::string());
  CHECK_EQ(buttons(state("downloaded")), std::string("Update & restart*|Install on next launch"));

  State scheduled = state("downloaded");
  scheduled.installOnNextLaunch = true;
  CHECK_EQ(buttons(scheduled), std::string("Update & restart*|Cancel scheduled update"));
  CHECK(updateView(scheduled, timeOfDay).scheduled);

  // After a failure the step that failed is offered again, and the website.
  for (const auto& [retry, label] : {std::pair{"check", "Check for updates"}, std::pair{"download", "Download update*"},
                                     std::pair{"install", "Update & restart*|Install on next launch"}}) {
    State failed = state("error");
    failed.retry = retry;
    failed.message = "No connection";
    CHECK_EQ(buttons(failed), std::string(label) + "|View GitHub release");
    CHECK(updateView(failed, timeOfDay).error);
    CHECK_EQ(updateView(failed, timeOfDay).message, std::string("No connection"));
  }

  // A portable folder updates itself like an installed copy.
  State portable = state("available");
  portable.mode = "portable";
  CHECK_EQ(buttons(portable), std::string("Download update*"));

  State downloading = state("downloading");
  UpdateView view = updateView(downloading, timeOfDay);
  CHECK(view.downloading && view.percent < 0);
  CHECK_EQ(view.amount, std::string("Checking your downloaded files"));
  downloading.progress = shard::contract::UpdateProgress{41.6, 8.1 * 1048576, 19.3 * 1048576, 5.25 * 1048576};
  downloading.downloadKind = "full";
  view = updateView(downloading, timeOfDay);
  CHECK_EQ(view.downloadTitle, std::string("Downloading full update"));
  CHECK_EQ(view.percentText, std::string("42%"));
  CHECK_EQ(view.amount, std::string("8.1 of 19.3 MB"));
  CHECK_EQ(view.speed.substr(view.speed.size() - 5), std::string(" MB/s"));

  State checked = state("up-to-date");
  CHECK_EQ(updateView(checked, timeOfDay).schedule, std::string("Checks at startup and every 12 hours"));
  checked.lastCheckedAt = 5;
  CHECK_EQ(updateView(checked, timeOfDay).schedule, std::string("Checks at startup and every 12 hours \xc2\xb7 Last checked t5"));
  CHECK_EQ(updateView(checked, timeOfDay, "C:\\feed").schedule,
           std::string("Developer update feed: C:\\feed \xc2\xb7 Checks at startup and every 12 hours \xc2\xb7 Last checked t5"));
  State disabled = state("disabled");
  disabled.mode = "disabled";
  CHECK(updateView(disabled, timeOfDay).schedule.empty());

  // The notice appears only for a version the user has not dismissed.
  CHECK(!updateNotice(state("up-to-date")).visible);
  CHECK(!updateNotice(state("error")).visible);
  CHECK_EQ(updateNotice(state("available")).label, std::string("Update available"));
  CHECK_EQ(updateNotice(state("downloading")).label, std::string("Downloading update"));
  CHECK_EQ(updateNotice(state("downloaded")).label, std::string("Update ready"));
  CHECK_EQ(updateNotice(scheduled).label, std::string("Updates on next launch"));
  State notInstalled = state("error");
  notInstalled.retry = "install";
  CHECK_EQ(updateNotice(notInstalled).label, std::string("Update not installed"));
  State dismissed = state("available");
  dismissed.dismissed = true;
  CHECK(!updateNotice(dismissed).visible);
}

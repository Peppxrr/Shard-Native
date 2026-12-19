#pragma once

// What the update notice and the Updates settings show for a state: every
// text, button and number, without any drawing. A page binds these values and
// passes a clicked button's action to perform().

#include "shard/contract/rpc.h"

#include <functional>
#include <string>
#include <vector>

namespace shard::update {

class UpdateService;

enum class UpdateAction { Check, Download, Install, Schedule, Unschedule, OpenRelease };

struct UpdateButton {
  UpdateAction action = UpdateAction::Check;
  std::string label;
  bool primary = false;
  bool enabled = true;
  bool busy = false;
};

struct UpdateView {
  std::string title;   // "A new version is available"
  std::string message; // empty: none
  bool error = false;
  bool ready = false; // a tick instead of the arrows
  std::string installedVersion;
  std::string newVersion; // empty: none known

  // Filled while a download runs. percent is negative while the files already
  // on disk are checked.
  bool downloading = false;
  std::string downloadTitle; // "Downloading changes"
  double percent = -1;
  std::string percentText; // "42%"
  std::string amount;      // "8.1 of 19.3 MB"
  std::string speed;       // "5.2 MB/s"

  bool scheduled = false; // installs on the next launch
  std::vector<UpdateButton> buttons;
  std::string hint;         // below the buttons
  std::string releaseNotes; // plain text
  std::string schedule;     // "Checks at startup and every 12 hours · ...", or the developer feed in use
};

// The small notice in the sidebar. It has a button that dismisses this
// version and otherwise leads to the Updates settings.
struct UpdateNotice {
  bool visible = false;
  bool ready = false;
  std::string label;
};

// `time` formats epoch milliseconds as a time of day the way the user's
// system does.
UpdateView updateView(const UpdateService& service, const std::function<std::string(double)>& time);
UpdateView updateView(const contract::UpdateState& state, const std::function<std::string(double)>& time,
                      const std::string& developerFeed = {});
UpdateNotice updateNotice(const contract::UpdateState& state);

void perform(UpdateService& service, UpdateAction action);

} // namespace shard::update

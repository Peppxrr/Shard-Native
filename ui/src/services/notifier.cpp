#include "services/notifier.h"

#include "services/core_messages.h"
#include "services/library_query.h"
#include "services/text.h"

#include "shard/util/json.h"

#include <algorithm>
#include <cmath>

namespace shard::ui::services {

using platform::PopupKind;
using util::jsonBoolOr;
using util::jsonStringOr;

void Notifier::toast(std::string text, ToastKind kind, std::string detail)
{
  options_.toast({kind, std::move(text), std::move(detail)});
}

void Notifier::announce(const std::string& popup, const std::string& system, PopupKind kind, bool always)
{
  const std::string& style = options_.settings().app.notificationStyle;
  if (style == "overlay")
    options_.popup({popup, kind});
  else if (style == "windows" && (always || !inView()))
    options_.system(system);
}

void Notifier::clip(const std::string& text)
{
  if (options_.settings().app.notificationStyle == "windows" && inView())
    return toast(text);
  announce(text, text, PopupKind::Clip);
}

void Notifier::trackSaves(const std::string& event, const nlohmann::json& params)
{
  if (!saves_.apply(event, params))
    return;
  if (!saves_.size()) {
    ++savingBatch_; // a timer that still runs is for an older batch
    savingQueued_ = savingShown_ = false;
    return;
  }
  if (event != "clip.queued" || savingShown_ || savingQueued_)
    return;
  savingQueued_ = true;
  options_.after(kSavingNotice, [this, weak = std::weak_ptr<int>(alive_), batch = savingBatch_] {
    if (!weak.lock() || batch != savingBatch_ || !saves_.size())
      return;
    savingQueued_ = false;
    savingShown_ = true;
    clip(saves_.size() > 1 ? "Saving " + std::to_string(saves_.size()) + " clips\xe2\x80\xa6" : "Saving clip\xe2\x80\xa6");
  });
}

// Windows keeps input for such a program away from the app's hotkeys. Said
// once per game and run, where the player is looking.
void Notifier::warnElevated(const std::string& name, const std::string& exe)
{
  if (!options_.elevationMatters || options_.hotkeysReachElevated())
    return;
  const auto& hotkeys = options_.settings().hotkeys;
  if (std::none_of(hotkeys.begin(), hotkeys.end(), [](const auto& hotkey) { return !hotkey.accelerator.empty(); }))
    return;
  if (!elevatedWarned_.insert(lowerText(exe)).second)
    return;
  const std::string text = name + " runs as administrator, so Shard's shortcuts can't reach it. Turn on Recording "
                                  "priority in Settings \xe2\x80\xba App to fix this.";
  options_.warn(text);
  announce("Shortcuts can't reach " + name + " (runs as admin)", text, PopupKind::Capture, true);
}

void Notifier::coreEvent(const std::string& event, const nlohmann::json& params, double now)
{
  trackSaves(event, params);
  if (event == "clip.saved") {
    clip(savedClipNotice(util::jsonNumberOr(params, "requestedSec", 0)));
  } else if (event == "recording.state") {
    const bool active = jsonBoolOr(params, "active", false);
    const std::string text = active ? "Recording started" : "Recording stopped";
    announce(text, text, active ? PopupKind::Recording : PopupKind::RecordingStopped);
  } else if (event == "game.changed") {
    const std::string exe = jsonStringOr(params, "exe", "");
    if (jsonBoolOr(params, "known", false) && jsonBoolOr(params, "elevated", false)) {
      const std::string name = jsonStringOr(params, "name", "");
      warnElevated(name.empty() ? exe : name, exe);
    }
  } else if (event == "capture.subject") {
    const std::string name = jsonStringOr(params, "name", "");
    if (jsonStringOr(params, "kind", "") != "game" || name.empty())
      return;
    // A game that is minimised and restored switches back and forth.
    if (name == lastGame_ && now - lastGameAt_ <= kSameGameMs)
      return;
    lastGame_ = name;
    lastGameAt_ = now;
    announce("Switched capture to " + name, "Switched capture to " + name, PopupKind::Capture);
  } else if (event == "error") {
    const auto text = describeCoreError(jsonStringOr(params, "code", ""), jsonStringOr(params, "message", ""));
    toast(text.text, ToastKind::Error, text.detail);
  }
}

} // namespace shard::ui::services

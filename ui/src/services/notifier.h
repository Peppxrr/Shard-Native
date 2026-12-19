// Which core events the user hears about, and where: the popup over the game,
// a system notification, or a message in the window. UI thread.
#pragma once

#include "platform/popup.h"
#include "services/app_services.h"

#include "shard/policy/clip_saves.h"

#include <set>

namespace shard::ui::services {

struct NotifierOptions {
  std::function<const contract::Settings&()> settings;
  std::function<void(const platform::PopupMessage&)> popup;
  std::function<void(const std::string& text)> system;
  std::function<void(const Toast&)> toast;
  std::function<void(const std::string& text)> warn; // developer console
  // Runs the task on the UI thread after the delay.
  std::function<void(std::chrono::milliseconds, Task)> after;
  std::function<bool()> hotkeysReachElevated;
  bool elevationMatters = false; // Windows
};

class Notifier {
public:
  // Saves normally finish within a second. When the encoder is starved the
  // core may wait much longer; "Saving clip..." then shows that the hotkey
  // worked, without claiming that a file exists.
  static constexpr std::chrono::milliseconds kSavingNotice{1000};
  static constexpr double kSameGameMs = 5000;

  explicit Notifier(NotifierOptions options) : options_(std::move(options)) {}

  void setWindow(const WindowState& window) { window_ = window; }
  void coreEvent(const std::string& event, const nlohmann::json& params, double now);
  void toast(std::string text, ToastKind kind = ToastKind::Info, std::string detail = {});

private:
  void clip(const std::string& text);
  // `always`: also as a system notification while the window has the focus.
  void announce(const std::string& popup, const std::string& system, platform::PopupKind kind, bool always = false);
  void trackSaves(const std::string& event, const nlohmann::json& params);
  void warnElevated(const std::string& name, const std::string& exe);
  bool inView() const { return window_.visible && !window_.minimized && window_.focused; }

  NotifierOptions options_;
  WindowState window_;
  policy::ClipSaveTracker saves_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  bool savingQueued_ = false;
  bool savingShown_ = false;
  uint64_t savingBatch_ = 0;
  std::string lastGame_;
  double lastGameAt_ = 0;
  std::set<std::string> elevatedWarned_;
};

} // namespace shard::ui::services

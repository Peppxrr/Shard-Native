// Global hotkeys.
//
// Windows: the app's own keyboard hook. Windows keeps input for programs that
// run as administrator away from it, so an elevated core (Recording priority)
// watches the keys itself and reports presses; while it does, the app's hook
// is ignored and nothing fires twice.
// Linux: the core registers the hotkeys with the desktop (KDE); elsewhere the
// shortcuts portal does.
#pragma once

#include "platform/keyboard_hook.h"
#include "platform/shortcuts.h"
#include "services/hotkey_matcher.h"

#include <mutex>

namespace shard::ui::services {

struct HotkeyOptions {
  Executor executor;
  bool linux = false;
  KeyLayout layout = KeyLayout::system();
  // "hotkeys.bind" on the core. The reply may come from any thread.
  std::function<void(nlohmann::json params, Callback<nlohmann::json> reply)> bind;
  std::function<void(const contract::HotkeyEntry&)> trigger; // UI thread
  std::function<void(bool covered)> coverageChanged;         // hotkeys reach elevated programs; UI thread
  std::function<std::unique_ptr<platform::KeyboardHook>(platform::KeyboardHook::Handler)> createHook =
      platform::createKeyboardHook;
  std::function<std::unique_ptr<platform::ShortcutPortal>(std::function<void(const std::string&)>)> createPortal =
      platform::createShortcutPortal;
};

class HotkeyManager final : public HotkeyService {
public:
  explicit HotkeyManager(HotkeyOptions options);
  ~HotkeyManager() override;

  void apply(const std::vector<contract::HotkeyEntry>& hotkeys);
  void coreReady(); // a (new) connection: the core has no bindings yet
  void coreGone();
  void corePressed(const std::string& id); // "hotkey.pressed"
  void systemResumed();
  void stop(); // no more triggers

  bool reachesElevated() const { return !options_.linux && backend_ == Backend::Core; }
  std::string backend() const; // for diagnostics

  const std::vector<HotkeyStatus>& status() const override { return statuses_; }
  void beginCapture(std::function<void(const HotkeyCapture&)> handler) override;
  void cancelCapture() override;
  void windowKey(const platform::KeyPress& press) override;
  void suspend() override;
  void resume() override;
  std::string conflict(const std::vector<contract::HotkeyEntry>& hotkeys, const std::string& accelerator,
                       const std::string& exceptId) const override;

private:
  enum class Backend { Unknown, Core, Own };

  bool quiet() const { return suspended_ || capturing_ || stopped_; }
  void pressed(const std::string& id);
  void sync();        // tells the core
  void useOwn();      // hook or portal
  void bindPortal(std::vector<contract::HotkeyEntry> hotkeys);
  void captured(const HotkeyCapture& capture);
  void setBackend(Backend backend);
  void setStatuses(std::vector<HotkeyStatus> statuses);

  HotkeyOptions options_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::vector<contract::HotkeyEntry> hotkeys_;
  std::vector<HotkeyStatus> statuses_;
  Backend backend_ = Backend::Unknown;
  bool connected_ = false;
  bool suspended_ = false;
  bool stopped_ = false;
  std::function<void(const HotkeyCapture&)> handler_; // of the running capture
  std::atomic<bool> capturing_{false};
  std::optional<nlohmann::json> bound_; // what the core was told last

  std::mutex mutex_;
  HotkeyMatcher matcher_; // read on the hook's thread
  std::unique_ptr<platform::ShortcutPortal> portal_;
  std::unique_ptr<platform::KeyboardHook> hook_; // last: its thread uses the rest
};

} // namespace shard::ui::services

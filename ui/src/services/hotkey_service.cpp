#include "services/hotkey_service.h"

#include "services/hotkey_rules.h"
#include "services/text.h"

#include "shard/util/json.h"

namespace shard::ui::services {

using nlohmann::json;

KeyLayout KeyLayout::system()
{
  return {platform::keyForCharacter, platform::characterOfKey};
}

namespace {

std::string description(const contract::HotkeyEntry& hotkey)
{
  if (std::string label = trimText(hotkey.label); !label.empty())
    return label;
  return hotkey.action == "save_clip" ? "Save clip" : "Toggle recording";
}

} // namespace

HotkeyManager::HotkeyManager(HotkeyOptions options) : options_(std::move(options))
{
  if (options_.linux)
    return;
  // The hook thread only matches; everything else happens on the UI thread.
  hook_ = options_.createHook([this](const platform::KeyPress& press) {
    if (capturing_) {
      options_.executor([this, weak = std::weak_ptr<int>(alive_), press] {
        if (weak.lock() && capturing_)
          if (const auto capture = captureKey(press, options_.layout, false))
            captured(*capture);
      });
      return;
    }
    std::string id;
    {
      const std::lock_guard lock(mutex_);
      id = matcher_.match(press);
    }
    if (!id.empty())
      options_.executor([this, weak = std::weak_ptr<int>(alive_), id] {
        if (weak.lock() && backend_ != Backend::Core)
          pressed(id);
      });
  });
}

HotkeyManager::~HotkeyManager() = default;

std::string HotkeyManager::backend() const
{
  if (options_.linux)
    return backend_ == Backend::Core ? "desktop shortcuts via the core"
           : backend_ == Backend::Own ? "shortcuts portal"
                                      : "pending";
  return backend_ == Backend::Core ? "keyboard hook in the elevated core"
         : hook_ && hook_->installed() ? "keyboard hook"
                                       : "none";
}

void HotkeyManager::setBackend(Backend backend)
{
  const bool before = reachesElevated();
  backend_ = backend;
  if (options_.coverageChanged && before != reachesElevated())
    options_.coverageChanged(reachesElevated());
}

void HotkeyManager::setStatuses(std::vector<HotkeyStatus> statuses)
{
  const auto same = [](const HotkeyStatus& a, const HotkeyStatus& b) {
    return a.id == b.id && a.accelerator == b.accelerator && a.ok == b.ok && a.error == b.error;
  };
  if (std::equal(statuses.begin(), statuses.end(), statuses_.begin(), statuses_.end(), same))
    return;
  statuses_ = std::move(statuses);
  changed.emit(statuses_);
}

void HotkeyManager::pressed(const std::string& id)
{
  if (quiet())
    return;
  for (const auto& hotkey : hotkeys_)
    if (hotkey.id == id) {
      const contract::HotkeyEntry copy = hotkey; // the handler may change the settings
      return options_.trigger(copy);
    }
}

void HotkeyManager::apply(const std::vector<contract::HotkeyEntry>& hotkeys)
{
  hotkeys_ = hotkeys;
  std::vector<HotkeyStatus> statuses;
  {
    const std::lock_guard lock(mutex_);
    statuses = matcher_.set(hotkeys_, options_.layout);
    if (hook_)
      hook_->watch(matcher_.keys());
  }
  // Until the core answers, the app's own hook keeps working.
  if (!options_.linux && backend_ != Backend::Core) {
    if (!hook_ || !hook_->installed())
      for (auto& status : statuses)
        if (status.ok && !status.accelerator.empty()) {
          status.ok = false;
          status.error = "Shard could not listen for keys. Restart the app to try again.";
        }
    setStatuses(std::move(statuses));
  }
  if (options_.linux && backend_ == Backend::Own)
    bindPortal(quiet() ? std::vector<contract::HotkeyEntry>() : hotkeys_);
  else
    sync();
}

void HotkeyManager::coreReady()
{
  connected_ = true;
  bound_.reset();
  setBackend(Backend::Unknown);
  sync();
}

void HotkeyManager::coreGone()
{
  connected_ = false;
  bound_.reset();
  if (backend_ == Backend::Core) {
    setBackend(Backend::Unknown);
    apply(hotkeys_); // the app's own hook takes over again
  }
}

void HotkeyManager::sync()
{
  if (!connected_ || stopped_ || backend_ == Backend::Own)
    return;
  // Desktop shortcuts would swallow the keys a capture waits for. The elevated
  // core only observes, so there its reports are just ignored meanwhile.
  json bindings = json::array();
  if (!options_.linux || !quiet())
    for (const auto& hotkey : hotkeys_)
      if (!hotkey.accelerator.empty())
        bindings.push_back(
            {{"id", hotkey.id}, {"accelerator", hotkey.accelerator}, {"description", description(hotkey)}});
  if (bound_ == bindings)
    return;
  bound_ = bindings;
  options_.bind({{"bindings", bindings}}, [this, weak = std::weak_ptr<int>(alive_), executor = options_.executor, bindings,
                                           hotkeys = hotkeys_](const Result<json>& result) {
    executor([this, weak, bindings, hotkeys, result] {
      if (!weak.lock() || stopped_ || bound_ != bindings)
        return; // replaced meanwhile
      if (!result) {
        bound_.reset(); // tried again on the next change or connection
        if (result.error().rfind("Method not found", 0) == 0)
          useOwn();
        return;
      }
      if (!util::jsonBoolOr(result.value(), "supported", false))
        return useOwn();
      setBackend(Backend::Core);
      if (quiet())
        return; // an empty set; the statuses still describe the real one
      std::vector<HotkeyStatus> statuses;
      const json empty = json::array();
      const json& results = result.value().contains("results") ? result.value()["results"] : empty;
      for (const auto& hotkey : hotkeys) {
        HotkeyStatus status{hotkey.id, hotkey.accelerator, hotkey.accelerator.empty(), {}};
        if (!status.ok) {
          status.error = "Not registered";
          for (const auto& entry : results)
            if (util::jsonStringOr(entry, "id", "") == hotkey.id) {
              status.ok = util::jsonBoolOr(entry, "ok", false);
              status.error = status.ok ? "" : util::jsonStringOr(entry, "error", status.error);
            }
        }
        statuses.push_back(std::move(status));
      }
      setStatuses(std::move(statuses));
    });
  });
}

void HotkeyManager::useOwn()
{
  setBackend(Backend::Own);
  bound_.reset();
  if (options_.linux && !portal_)
    portal_ = options_.createPortal([this](const std::string& id) {
      options_.executor([this, weak = std::weak_ptr<int>(alive_), id] {
        if (weak.lock() && backend_ == Backend::Own)
          pressed(id);
      });
    });
  apply(hotkeys_);
}

void HotkeyManager::bindPortal(std::vector<contract::HotkeyEntry> hotkeys)
{
  if (!portal_) {
    std::vector<HotkeyStatus> statuses;
    for (const auto& hotkey : hotkeys_)
      statuses.push_back({hotkey.id, hotkey.accelerator, hotkey.accelerator.empty(),
                          hotkey.accelerator.empty() ? "" : "This desktop has no service for global shortcuts"});
    return setStatuses(std::move(statuses));
  }
  std::vector<platform::Shortcut> shortcuts;
  for (const auto& hotkey : hotkeys)
    if (!hotkey.accelerator.empty())
      shortcuts.push_back({hotkey.id, hotkey.accelerator, description(hotkey)});
  if (shortcuts.empty())
    return portal_->bind({}, [](auto) {});
  portal_->bind(std::move(shortcuts), [this, weak = std::weak_ptr<int>(alive_), hotkeys](auto results) {
    options_.executor([this, weak, hotkeys, results = std::move(results)] {
      if (!weak.lock() || stopped_)
        return;
      std::vector<HotkeyStatus> statuses;
      for (const auto& hotkey : hotkeys) {
        HotkeyStatus status{hotkey.id, hotkey.accelerator, true, {}};
        for (const auto& result : results)
          if (result.id == hotkey.id) {
            status.error = result.error;
            status.ok = result.error.empty();
          }
        statuses.push_back(std::move(status));
      }
      setStatuses(std::move(statuses));
    });
  });
}

void HotkeyManager::corePressed(const std::string& id)
{
  if (backend_ == Backend::Core)
    pressed(id);
}

void HotkeyManager::systemResumed()
{
  if (hook_)
    hook_->reinstall();
}

void HotkeyManager::stop()
{
  cancelCapture();
  stopped_ = true;
  hook_.reset();
  portal_.reset();
}

// ------------------------------------------------------------ new hotkeys

void HotkeyManager::beginCapture(std::function<void(const HotkeyCapture&)> handler)
{
  cancelCapture();
  handler_ = std::move(handler);
  if (stopped_ || (!options_.linux && (!hook_ || !hook_->installed())))
    return options_.executor([handler = std::exchange(handler_, nullptr)] {
      handler({HotkeyCapture::Kind::Cancelled, {}, "Could not listen for keys. Try again."});
    });
  capturing_ = true;
  if (hook_)
    hook_->setExclusive(true);
  if (options_.linux)
    apply(hotkeys_);
}

void HotkeyManager::captured(const HotkeyCapture& capture)
{
  using Kind = HotkeyCapture::Kind;
  if (capture.kind != Kind::Captured && capture.kind != Kind::Cancelled) {
    const auto handler = handler_; // it may end the capture
    return handler(capture);
  }
  capturing_ = false;
  if (hook_)
    hook_->setExclusive(false);
  if (options_.linux)
    apply(hotkeys_);
  const auto handler = std::exchange(handler_, nullptr);
  handler(capture);
}

void HotkeyManager::cancelCapture()
{
  if (capturing_)
    captured({HotkeyCapture::Kind::Cancelled, {}, {}});
}

void HotkeyManager::windowKey(const platform::KeyPress& press)
{
  if (capturing_ && options_.linux)
    if (const auto capture = captureKey(press, options_.layout, true))
      captured(*capture);
}

void HotkeyManager::suspend()
{
  if (std::exchange(suspended_, true))
    return;
  if (options_.linux)
    apply(hotkeys_);
}

void HotkeyManager::resume()
{
  if (!std::exchange(suspended_, false))
    return;
  apply(hotkeys_);
}

std::string HotkeyManager::conflict(const std::vector<contract::HotkeyEntry>& hotkeys, const std::string& accelerator,
                                    const std::string& exceptId) const
{
  return hotkeyConflict(hotkeys, accelerator, exceptId);
}

} // namespace shard::ui::services

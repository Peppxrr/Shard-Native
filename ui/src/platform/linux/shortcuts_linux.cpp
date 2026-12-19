// The XDG GlobalShortcuts portal. A session binds its shortcuts once, so new
// settings close the session and open another. The desktop may ask the user
// to confirm, which can take as long as the user likes; a newer bind() stops
// waiting for an older one.
#include "platform/shortcuts.h"

#include "platform/threads.h"

#include <systemd/sd-bus.h>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace shard::ui::platform {

namespace {

constexpr const char* kPortal = "org.freedesktop.portal.Desktop";
constexpr const char* kPortalPath = "/org/freedesktop/portal/desktop";
constexpr const char* kShortcuts = "org.freedesktop.portal.GlobalShortcuts";
constexpr uint64_t kCallTimeout = 5 * 1000 * 1000;

// "Ctrl+Shift+F8" -> "CTRL+SHIFT+F8", keys as XKB key names.
std::string trigger(const std::string& accelerator)
{
  static const std::map<std::string, std::string> keys = {
      {"space", "space"},   {"plus", "plus"},         {"enter", "Return"},   {"return", "Return"},
      {"tab", "Tab"},       {"escape", "Escape"},     {"esc", "Escape"},     {"backspace", "BackSpace"},
      {"delete", "Delete"}, {"insert", "Insert"},     {"home", "Home"},      {"end", "End"},
      {"pageup", "Prior"},  {"pagedown", "Next"},     {"up", "Up"},          {"down", "Down"},
      {"left", "Left"},     {"right", "Right"},       {"printscreen", "Print"}, {"pause", "Pause"},
      {"scrolllock", "Scroll_Lock"}};
  std::string out;
  for (size_t start = 0; start <= accelerator.size();) {
    size_t end = accelerator.find('+', start);
    if (end == start) // "Ctrl++": the key is the plus sign
      end = start + 1;
    end = std::min(end, accelerator.size());
    std::string part = accelerator.substr(start, end - start), lower;
    for (const char c : part)
      lower += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    start = end + 1;
    std::string name;
    if (lower == "ctrl" || lower == "control" || lower == "cmdorctrl" || lower == "commandorcontrol")
      name = "CTRL";
    else if (lower == "alt" || lower == "option")
      name = "ALT";
    else if (lower == "shift")
      name = "SHIFT";
    else if (lower == "super" || lower == "meta" || lower == "cmd" || lower == "command")
      name = "LOGO";
    else if (const auto it = keys.find(lower); it != keys.end())
      name = it->second;
    else if (lower.rfind("num", 0) == 0 && lower.size() == 4 && lower[3] >= '0' && lower[3] <= '9')
      name = "KP_" + lower.substr(3);
    else if (part.size() == 1)
      name = lower;
    else
      name = part; // F1..F24
    out += (out.empty() ? "" : "+") + name;
  }
  return out;
}

class PortalShortcuts final : public ShortcutPortal {
public:
  explicit PortalShortcuts(std::function<void(const std::string&)> pressed) : pressed_(std::move(pressed))
  {
    thread_ = std::thread([this] { run(); });
  }

  ~PortalShortcuts() override
  {
    quit_ = true;
    thread_.join();
  }

  void bind(std::vector<Shortcut> shortcuts, std::function<void(std::vector<ShortcutResult>)> done) override
  {
    const std::lock_guard lock(mutex_);
    if (pending_ && pending_->second) // replaced before it was even sent
      pending_->second(failAll(pending_->first, "Replaced by newer settings"));
    pending_.emplace(std::move(shortcuts), std::move(done));
    ++generation_;
  }

private:
  struct Response {
    uint32_t code = 2;
    std::string session;
    std::map<std::string, std::string> bound; // id -> trigger description
  };

  static std::vector<ShortcutResult> failAll(const std::vector<Shortcut>& shortcuts, const std::string& error)
  {
    std::vector<ShortcutResult> out;
    for (const auto& shortcut : shortcuts)
      out.push_back({shortcut.id, error});
    return out;
  }

  // a{sv} of a Response: session_handle, shortcuts.
  static int onResponse(sd_bus_message* message, void* target, sd_bus_error*)
  {
    auto& response = *static_cast<std::optional<Response>*>(target);
    Response read;
    if (sd_bus_message_read(message, "u", &read.code) < 0 || sd_bus_message_enter_container(message, 'a', "{sv}") < 0)
      return 0;
    while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
      const char* key = nullptr;
      sd_bus_message_read(message, "s", &key);
      const std::string name = key ? key : "";
      const char* value = nullptr;
      if (name == "session_handle" && sd_bus_message_enter_container(message, 'v', "s") > 0) {
        sd_bus_message_read(message, "s", &value);
        read.session = value ? value : "";
        sd_bus_message_exit_container(message);
      } else if (name == "shortcuts" && sd_bus_message_enter_container(message, 'v', "a(sa{sv})") > 0) {
        sd_bus_message_enter_container(message, 'a', "(sa{sv})");
        while (sd_bus_message_enter_container(message, 'r', "sa{sv}") > 0) {
          const char* id = nullptr;
          sd_bus_message_read(message, "s", &id);
          std::string description;
          sd_bus_message_enter_container(message, 'a', "{sv}");
          while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
            const char* field = nullptr;
            sd_bus_message_read(message, "s", &field);
            if (field && std::string(field) == "trigger_description" &&
                sd_bus_message_enter_container(message, 'v', "s") > 0) {
              sd_bus_message_read(message, "s", &value);
              description = value ? value : "";
              sd_bus_message_exit_container(message);
            } else {
              sd_bus_message_skip(message, "v");
            }
            sd_bus_message_exit_container(message);
          }
          sd_bus_message_exit_container(message);
          sd_bus_message_exit_container(message);
          if (id)
            read.bound[id] = description;
        }
        sd_bus_message_exit_container(message);
        sd_bus_message_exit_container(message);
      } else {
        sd_bus_message_skip(message, "v");
      }
      sd_bus_message_exit_container(message);
    }
    response = std::move(read);
    return 0;
  }

  static int onActivated(sd_bus_message* message, void* self, sd_bus_error*)
  {
    auto& portal = *static_cast<PortalShortcuts*>(self);
    const char* session = nullptr;
    const char* id = nullptr;
    if (sd_bus_message_read(message, "os", &session, &id) >= 0 && session && id && portal.session_ == session)
      portal.pressed_(id);
    return 0;
  }

  // Calls a portal method that answers through a Request object, and waits
  // for the answer. `append` adds the arguments before the options.
  std::optional<Response> request(const char* method, const std::function<bool(sd_bus_message*)>& append,
                                  const std::string& tokenKey, uint64_t generation)
  {
    const std::string token = "shard" + std::to_string(++tokens_);
    const char* unique = nullptr;
    sd_bus_get_unique_name(bus_, &unique);
    std::string sender = unique ? unique + 1 : "";
    for (char& c : sender)
      if (c == '.')
        c = '_';
    const std::string path = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;
    std::optional<Response> response;
    sd_bus_slot* slot = nullptr;
    sd_bus_match_signal(bus_, &slot, kPortal, path.c_str(), "org.freedesktop.portal.Request", "Response", onResponse,
                        &response);
    sd_bus_message* call = nullptr;
    bool sent = sd_bus_message_new_method_call(bus_, &call, kPortal, kPortalPath, kShortcuts, method) >= 0 && append(call);
    if (sent) {
      if (tokenKey.empty())
        sent = sd_bus_message_append(call, "a{sv}", 1, "handle_token", "s", token.c_str()) >= 0;
      else
        sent = sd_bus_message_append(call, "a{sv}", 2, "handle_token", "s", token.c_str(), tokenKey.c_str(), "s",
                                     token.c_str()) >= 0;
    }
    sent = sent && sd_bus_call(bus_, call, kCallTimeout, nullptr, nullptr) >= 0;
    sd_bus_message_unref(call);
    while (sent && !response && !quit_ && generation == generation_) {
      while (sd_bus_process(bus_, nullptr) > 0)
        ;
      if (!response)
        sd_bus_wait(bus_, 100 * 1000);
    }
    sd_bus_slot_unref(slot);
    return response;
  }

  void closeSession()
  {
    if (!session_.empty())
      sd_bus_call_method(bus_, kPortal, session_.c_str(), "org.freedesktop.portal.Session", "Close", nullptr, nullptr, "");
    session_.clear();
  }

  void apply(const std::vector<Shortcut>& shortcuts, const std::function<void(std::vector<ShortcutResult>)>& done,
             uint64_t generation)
  {
    closeSession();
    auto results = failAll(shortcuts, "The desktop did not answer");
    if (shortcuts.empty())
      return done({});
    const auto created = request("CreateSession", [](sd_bus_message*) { return true; }, "session_handle_token", generation);
    if (created && created->code == 0 && !created->session.empty()) {
      session_ = created->session;
      const auto bound = request(
          "BindShortcuts",
          [&](sd_bus_message* call) {
            if (sd_bus_message_append(call, "o", session_.c_str()) < 0 ||
                sd_bus_message_open_container(call, 'a', "(sa{sv})") < 0)
              return false;
            for (const auto& shortcut : shortcuts)
              if (sd_bus_message_append(call, "(sa{sv})", shortcut.id.c_str(), 2, "description", "s",
                                        shortcut.description.c_str(), "preferred_trigger", "s",
                                        trigger(shortcut.accelerator).c_str()) < 0)
                return false;
            return sd_bus_message_close_container(call) >= 0 && sd_bus_message_append(call, "s", "") >= 0;
          },
          {}, generation);
      if (bound && bound->code == 0) {
        for (auto& result : results)
          result.error = bound->bound.contains(result.id) ? "" : "The desktop did not accept this shortcut";
      } else if (bound) {
        results = failAll(shortcuts, bound->code == 1 ? "Not confirmed in the desktop's dialog"
                                                      : "The desktop refused the shortcuts");
      }
    } else if (created) {
      results = failAll(shortcuts, "The desktop's shortcut service refused a session");
    }
    if (generation != generation_)
      results = failAll(shortcuts, "Replaced by newer settings");
    done(std::move(results));
  }

  void run()
  {
    setThreadName("shortcuts portal");
    if (sd_bus_open_user(&bus_) < 0)
      bus_ = nullptr;
    if (bus_) {
      // Apps outside Flatpak name themselves; older portals do not know the
      // call, which does not matter.
      sd_bus_call_method(bus_, kPortal, kPortalPath, "org.freedesktop.host.portal.Registry", "Register", nullptr, nullptr,
                         "sa{sv}", "com.shard.app", 0);
      sd_bus_match_signal(bus_, nullptr, kPortal, kPortalPath, kShortcuts, "Activated", onActivated, this);
    }
    while (!quit_) {
      std::optional<std::pair<std::vector<Shortcut>, std::function<void(std::vector<ShortcutResult>)>>> next;
      uint64_t generation = 0;
      {
        const std::lock_guard lock(mutex_);
        next.swap(pending_);
        generation = generation_;
      }
      if (next) {
        if (bus_)
          apply(next->first, next->second, generation);
        else
          next->second(failAll(next->first, "No connection to the desktop"));
        continue;
      }
      if (!bus_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        continue;
      }
      while (sd_bus_process(bus_, nullptr) > 0)
        ;
      sd_bus_wait(bus_, 100 * 1000);
    }
    if (bus_) {
      closeSession();
      sd_bus_flush_close_unref(bus_);
    }
  }

  std::function<void(const std::string&)> pressed_;
  sd_bus* bus_ = nullptr;
  std::string session_; // portal thread
  uint64_t tokens_ = 0;
  std::mutex mutex_;
  std::optional<std::pair<std::vector<Shortcut>, std::function<void(std::vector<ShortcutResult>)>>> pending_;
  std::atomic<uint64_t> generation_{0};
  std::atomic<bool> quit_{false};
  std::thread thread_;
};

} // namespace

std::unique_ptr<ShortcutPortal> createShortcutPortal(std::function<void(const std::string& id)> pressed)
{
  return std::make_unique<PortalShortcuts>(std::move(pressed));
}

} // namespace shard::ui::platform

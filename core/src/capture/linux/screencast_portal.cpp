#include "capture/linux/screencast_portal.h"

#include "log.h"

#include <systemd/sd-bus.h>

#include <fcntl.h>

#include <cstdio>

#include <optional>
#include <random>

namespace shard::capture {

namespace {

constexpr const char* kService = "org.freedesktop.portal.Desktop";
constexpr const char* kObject = "/org/freedesktop/portal/desktop";
constexpr const char* kScreenCast = "org.freedesktop.portal.ScreenCast";
constexpr uint64_t kCallTimeoutUs = 10'000'000;
constexpr uint64_t kPollUs = 200'000;

constexpr uint32_t kSourceMonitor = 1;
constexpr uint32_t kPersistUntilRevoked = 2;

// Any D-Bus value as JSON: dictionaries with string keys become objects,
// structs and arrays arrays. Values JSON cannot hold become null.
nlohmann::json readValue(sd_bus_message* m)
{
  char type = 0;
  const char* contents = nullptr;
  if (sd_bus_message_peek_type(m, &type, &contents) <= 0)
    return nullptr;
  switch (type) {
  case 's':
  case 'o':
  case 'g': {
    const char* value = nullptr;
    sd_bus_message_read_basic(m, type, &value);
    return value ? nlohmann::json(value) : nlohmann::json();
  }
  case 'b': {
    int value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value != 0;
  }
  case 'y': {
    uint8_t value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case 'q': {
    uint16_t value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case 'u': {
    uint32_t value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case 't': {
    uint64_t value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case 'n': {
    int16_t value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case 'i': {
    int32_t value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case 'x': {
    int64_t value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case 'd': {
    double value = 0;
    sd_bus_message_read_basic(m, type, &value);
    return value;
  }
  case SD_BUS_TYPE_VARIANT: {
    if (sd_bus_message_enter_container(m, type, contents) <= 0)
      return nullptr;
    nlohmann::json value = readValue(m);
    sd_bus_message_exit_container(m);
    return value;
  }
  case SD_BUS_TYPE_STRUCT:
  case SD_BUS_TYPE_ARRAY: {
    // `contents` belongs to the message and changes while it is read.
    const bool dictionary = type == SD_BUS_TYPE_ARRAY && contents && contents[0] == '{';
    const std::string entry = dictionary ? std::string(contents + 1, std::string(contents).size() - 2) : std::string();
    if (sd_bus_message_enter_container(m, type, contents) < 0)
      return nullptr;
    nlohmann::json out = dictionary ? nlohmann::json::object() : nlohmann::json::array();
    while (sd_bus_message_at_end(m, 0) == 0) {
      if (!dictionary) {
        out.push_back(readValue(m));
        continue;
      }
      if (sd_bus_message_enter_container(m, SD_BUS_TYPE_DICT_ENTRY, entry.c_str()) <= 0)
        break;
      const nlohmann::json key = readValue(m);
      nlohmann::json value = readValue(m);
      if (key.is_string())
        out[key.get<std::string>()] = std::move(value);
      sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return out;
  }
  default:
    sd_bus_message_skip(m, nullptr);
    return nullptr;
  }
}

// Unique per request, and hard to guess for other programs on the bus.
std::string newToken()
{
  static std::random_device random;
  char text[32];
  std::snprintf(text, sizeof(text), "shard_%08x%08x", random(), random());
  return text;
}

std::string errorText(int code, const sd_bus_error& error)
{
  return error.message ? std::string(error.message) : "errno " + std::to_string(-code);
}

int onClosed(sd_bus_message*, void* closed, sd_bus_error*)
{
  *static_cast<bool*>(closed) = true;
  return 0;
}

} // namespace

struct ScreencastPortal::Reply {
  std::optional<uint32_t> response;
  nlohmann::json results;

  static int receive(sd_bus_message* m, void* userdata, sd_bus_error*)
  {
    auto* reply = static_cast<Reply*>(userdata);
    uint32_t response = 2;
    if (sd_bus_message_read_basic(m, 'u', &response) < 0)
      return 0;
    reply->results = readValue(m);
    reply->response = response;
    return 0;
  }
};

uint32_t ScreencastPortal::property(const char* name)
{
  uint32_t value = 0;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_get_property_trivial(bus_, kService, kObject, kScreenCast, name, &error, 'u', &value);
  sd_bus_error_free(&error);
  return value;
}

ScreencastPortal::Outcome ScreencastPortal::request(const char* method, const Arguments& arguments,
                                                    const Arguments& options, const std::function<bool()>& cancelled,
                                                    nlohmann::json& results, std::string& reason)
{
  const char* unique = nullptr;
  sd_bus_get_unique_name(bus_, &unique);
  const std::string token = newToken();
  const std::string path = portalRequestPath(unique ? unique : "", token);
  // The answer may come before the call returns, so listen first.
  Reply reply;
  sd_bus_slot* slot = nullptr;
  sd_bus_slot* movedSlot = nullptr;
  sd_bus_message* call = nullptr;
  sd_bus_message* handle = nullptr;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int r = sd_bus_match_signal(bus_, &slot, kService, path.c_str(), "org.freedesktop.portal.Request", "Response",
                              Reply::receive, &reply);
  if (r >= 0)
    r = sd_bus_message_new_method_call(bus_, &call, kService, kObject, kScreenCast, method);
  if (r >= 0)
    r = arguments(call);
  if (r >= 0)
    r = sd_bus_message_open_container(call, 'a', "{sv}");
  if (r >= 0)
    r = sd_bus_message_append(call, "{sv}", "handle_token", "s", token.c_str());
  if (r >= 0)
    r = options(call);
  if (r >= 0)
    r = sd_bus_message_close_container(call);
  if (r >= 0)
    r = sd_bus_call(bus_, call, kCallTimeoutUs, &error, &handle);
  const char* actual = nullptr;
  if (r >= 0 && sd_bus_message_read_basic(handle, 'o', &actual) >= 0 && actual && path != actual)
    // Portals before 0.9 chose the path themselves.
    r = sd_bus_match_signal(bus_, &movedSlot, kService, actual, "org.freedesktop.portal.Request", "Response",
                            Reply::receive, &reply);

  Outcome outcome = Outcome::Failed;
  if (r < 0) {
    reason = "portal_unavailable";
    logFormat("[capture][warn] screencast portal: %s failed: %s", method, errorText(r, error).c_str());
  } else {
    while (!reply.response && r >= 0 && !cancelled()) {
      r = sd_bus_process(bus_, nullptr);
      if (r == 0)
        r = sd_bus_wait(bus_, kPollUs);
    }
    if (reply.response) {
      results = std::move(reply.results);
      switch (portalAnswer(*reply.response)) {
      case PortalAnswer::Granted: outcome = Outcome::Granted; break;
      case PortalAnswer::Cancelled: outcome = Outcome::Denied; break;
      case PortalAnswer::Failed: reason = "portal_failed"; break;
      }
      if (outcome == Outcome::Failed)
        logFormat("[capture][warn] screencast portal: %s was refused (response %u)", method, *reply.response);
    } else if (r < 0) {
      reason = "portal_unavailable";
      logFormat("[capture][warn] screencast portal: the session bus failed (errno %d)", -r);
    } else {
      // Takes the dialog away.
      sd_bus_call_method(bus_, kService, path.c_str(), "org.freedesktop.portal.Request", "Close", nullptr, nullptr, "");
      outcome = Outcome::Cancelled;
    }
  }
  sd_bus_error_free(&error);
  sd_bus_message_unref(handle);
  sd_bus_message_unref(call);
  sd_bus_slot_unref(movedSlot);
  sd_bus_slot_unref(slot);
  return outcome;
}

int ScreencastPortal::openRemote()
{
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message* reply = nullptr;
  int fd = -1;
  int r = sd_bus_call_method(bus_, kService, kObject, kScreenCast, "OpenPipeWireRemote", &error, &reply, "oa{sv}",
                             session_.c_str(), 0);
  if (r >= 0)
    r = sd_bus_message_read_basic(reply, 'h', &fd);
  // The message closes its own descriptor.
  const int own = r >= 0 ? fcntl(fd, F_DUPFD_CLOEXEC, 3) : -1;
  if (own < 0)
    logFormat("[capture][warn] screencast portal: no PipeWire connection: %s", errorText(r, error).c_str());
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  return own;
}

ScreencastPortal::Outcome ScreencastPortal::open(const std::string& restoreToken, const std::function<bool()>& cancelled,
                                                 Cast& cast, std::string& reason)
{
  close();
  int r = sd_bus_open_user(&bus_);
  if (r < 0) {
    bus_ = nullptr;
    reason = "portal_unavailable";
    logFormat("[capture][warn] no session bus for the screencast portal (errno %d)", -r);
    return Outcome::Failed;
  }
  const uint32_t version = property("version");
  const uint32_t sources = property("AvailableSourceTypes");
  if (!version || !(sources & kSourceMonitor)) {
    reason = "portal_unavailable";
    logFormat("[capture][warn] the desktop offers no screencast portal (version %u, sources %u)", version, sources);
    close();
    return Outcome::Failed;
  }
  const uint32_t cursorMode = portalCursorMode(version, property("AvailableCursorModes"));

  const auto none = [](sd_bus_message*) { return 0; };
  nlohmann::json results;
  Outcome outcome = request(
      "CreateSession", none,
      [](sd_bus_message* m) {
        return sd_bus_message_append(m, "{sv}", "session_handle_token", "s", newToken().c_str());
      },
      cancelled, results, reason);
  if (outcome == Outcome::Granted) {
    const auto handle = portalSessionHandle(results);
    session_ = handle.value_or("");
    if (session_.empty()) {
      reason = "portal_failed";
      outcome = Outcome::Failed;
    }
  }
  const auto session = [this](sd_bus_message* m) { return sd_bus_message_append(m, "o", session_.c_str()); };
  if (outcome == Outcome::Granted) {
    closed_ = false;
    sd_bus_match_signal(bus_, &closedSlot_, kService, session_.c_str(), "org.freedesktop.portal.Session", "Closed",
                        onClosed, &closed_);
    outcome = request(
        "SelectSources", session,
        [&](sd_bus_message* m) {
          int e = sd_bus_message_append(m, "{sv}{sv}", "types", "u", kSourceMonitor, "multiple", "b", 0);
          if (e >= 0 && cursorMode)
            e = sd_bus_message_append(m, "{sv}", "cursor_mode", "u", cursorMode);
          if (e >= 0 && version >= 4)
            e = sd_bus_message_append(m, "{sv}", "persist_mode", "u", kPersistUntilRevoked);
          if (e >= 0 && version >= 4 && !restoreToken.empty())
            e = sd_bus_message_append(m, "{sv}", "restore_token", "s", restoreToken.c_str());
          return e;
        },
        cancelled, results, reason);
  }
  if (outcome == Outcome::Granted)
    outcome = request(
        "Start",
        [&](sd_bus_message* m) { return sd_bus_message_append(m, "os", session_.c_str(), ""); }, none, cancelled,
        results, reason);
  if (outcome == Outcome::Granted) {
    const auto stream = portalStream(results);
    cast.fd = stream ? openRemote() : -1;
    if (cast.fd >= 0) {
      cast.stream = *stream;
      logFormat("[capture] screencast granted: node %u, portal version %u, cursor %s", stream->nodeId, version,
                cursorMode == 2 ? "embedded" : "not available");
      return Outcome::Granted;
    }
    reason = "portal_failed";
    outcome = Outcome::Failed;
  }
  close();
  return outcome;
}

void ScreencastPortal::close()
{
  if (!bus_)
    return;
  if (!session_.empty() && !closed_)
    sd_bus_call_method(bus_, kService, session_.c_str(), "org.freedesktop.portal.Session", "Close", nullptr, nullptr, "");
  sd_bus_slot_unref(closedSlot_);
  closedSlot_ = nullptr;
  sd_bus_flush_close_unref(bus_);
  bus_ = nullptr;
  session_.clear();
  closed_ = false;
}

bool ScreencastPortal::closedByDesktop()
{
  while (bus_ && !closed_ && sd_bus_process(bus_, nullptr) > 0) {
  }
  return closed_;
}

} // namespace shard::capture

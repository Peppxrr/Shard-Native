#include "platform/linux/tray_linux.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

namespace shard::ui::platform {

namespace {

constexpr const char* kWatcher = "org.kde.StatusNotifierWatcher";
constexpr const char* kWatcherPath = "/StatusNotifierWatcher";
constexpr const char* kItemInterface = "org.kde.StatusNotifierItem";
constexpr const char* kItemPath = "/StatusNotifierItem"; // assumed by the watcher
constexpr const char* kMenuInterface = "com.canonical.dbusmenu";
constexpr const char* kMenuPath = "/MenuBar";

constexpr int kRoot = 0; // the menu itself, by the protocol

Tray& trayOf(void* self)
{
  return *static_cast<Tray*>(self);
}

// The id of an entry and all its properties: "ia{sv}".
int appendEntry(sd_bus_message* reply, const TrayItem& item)
{
  return item.label ? sd_bus_message_append(reply, "ia{sv}", item.id, 1, "label", "s", item.label)
                    : sd_bus_message_append(reply, "ia{sv}", item.id, 1, "type", "s", "separator");
}

int appendRoot(sd_bus_message* reply)
{
  return sd_bus_message_append(reply, "ia{sv}", kRoot, 1, "children-display", "s", "submenu");
}

// "(ia{sv}av)" without children.
int appendLeaf(sd_bus_message* reply, const TrayItem& item)
{
  int result = sd_bus_message_open_container(reply, 'r', "ia{sv}av");
  if (result >= 0)
    result = appendEntry(reply, item);
  if (result >= 0)
    result = sd_bus_message_append(reply, "av", 0);
  return result < 0 ? result : sd_bus_message_close_container(reply);
}

} // namespace

const sd_bus_vtable Tray::kItem[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("WindowId", "i", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName", "s", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("ItemIsMenu", "b", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", property, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("Activate", "ii", "", activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", activate, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

const sd_bus_vtable Tray::kMenu[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Version", "u", menuProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", menuProperty, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", getLayout, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", getGroupProperties, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetProperty", "is", "v", getProperty, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Event", "isvu", "", event, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AboutToShow", "i", "b", aboutToShow, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_VTABLE_END,
};

void Tray::start(sd_bus* bus)
{
  bus_ = bus;
  if (sd_bus_add_object_vtable(bus_, nullptr, kItemPath, kItemInterface, kItem, this) < 0 ||
      sd_bus_add_object_vtable(bus_, nullptr, kMenuPath, kMenuInterface, kMenu, this) < 0)
    return;
  // The watcher comes and goes with the desktop's panel. Listen first, so that
  // none is missed between asking and listening.
  sd_bus_add_match(bus_, nullptr,
                   "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
                   "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'",
                   watcherChanged, this);
  sd_bus_match_signal(bus_, nullptr, kWatcher, kWatcherPath, kWatcher, nullptr, hostChanged, this);
  announce();
}

void Tray::stop()
{
  bus_ = nullptr;
  setThere(false);
}

void Tray::setRecording(bool recording)
{
  if (recording == std::exchange(recording_, recording) || !bus_)
    return;
  for (const TrayItem& item : trayMenu(recording_))
    if (item.action == &DesktopOptions::toggleRecording)
      sd_bus_emit_signal(bus_, kMenuPath, kMenuInterface, "ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 1, item.id, 1,
                         "label", "s", item.label, 0);
}

void Tray::tick()
{
  if (Clock::now() < giveUpAt_)
    return;
  giveUpAt_ = Clock::time_point::max();
  options_.withoutTray();
}

void Tray::setThere(bool there)
{
  if (there)
    giveUpAt_ = Clock::time_point::max();
  else if (there_)
    giveUpAt_ = Clock::now() + kPatience; // a panel that restarts is back by then
  there_ = there;
}

// Without waiting: some trays read the icon before they answer.
void Tray::announce()
{
  const char* name = nullptr;
  if (sd_bus_get_unique_name(bus_, &name) >= 0)
    sd_bus_call_method_async(bus_, nullptr, kWatcher, kWatcherPath, kWatcher, "RegisterStatusNotifierItem", registered, this,
                             "s", name);
}

// A watcher without a host knows the icon, but nobody shows it.
void Tray::askForHost()
{
  sd_bus_call_method_async(bus_, nullptr, kWatcher, kWatcherPath, "org.freedesktop.DBus.Properties", "Get", hostKnown, this,
                           "ss", kWatcher, "IsStatusNotifierHostRegistered");
}

int Tray::watcherChanged(sd_bus_message* message, void* self, sd_bus_error*)
{
  const char *name = nullptr, *before = nullptr, *now = nullptr;
  if (sd_bus_message_read(message, "sss", &name, &before, &now) < 0)
    return 0;
  if (*now)
    trayOf(self).announce();
  else
    trayOf(self).setThere(false);
  return 0;
}

int Tray::hostChanged(sd_bus_message* message, void* self, sd_bus_error*)
{
  if (sd_bus_message_is_signal(message, kWatcher, "StatusNotifierHostRegistered") > 0 ||
      sd_bus_message_is_signal(message, kWatcher, "StatusNotifierHostUnregistered") > 0)
    trayOf(self).askForHost();
  return 0;
}

int Tray::registered(sd_bus_message* message, void* self, sd_bus_error*)
{
  if (!sd_bus_message_is_method_error(message, nullptr))
    trayOf(self).askForHost();
  return 0;
}

int Tray::hostKnown(sd_bus_message* message, void* self, sd_bus_error*)
{
  int host = 0;
  trayOf(self).setThere(!sd_bus_message_is_method_error(message, nullptr) &&
                        sd_bus_message_read(message, "v", "b", &host) >= 0 && host);
  return 0;
}

int Tray::property(sd_bus*, const char*, const char*, const char* name, sd_bus_message* reply, void* self, sd_bus_error*)
{
  const DesktopOptions& options = trayOf(self).options_;
  const std::string_view which = name;
  if (which == "WindowId")
    return sd_bus_message_append(reply, "i", 0);
  if (which == "ItemIsMenu")
    return sd_bus_message_append(reply, "b", 0); // a click opens the window
  if (which == "Menu")
    return sd_bus_message_append(reply, "o", kMenuPath);
  if (which == "ToolTip")
    return sd_bus_message_append(reply, "(sa(iiay)ss)", "", 0, options.tooltip.c_str(), "");
  const char* text = which == "Category" ? "ApplicationStatus"
                     : which == "Id"     ? "com.shard.app"
                     : which == "Status" ? "Active"
                     : which == "Title"  ? options.tooltip.c_str()
                                         : options.icon.c_str(); // IconName, which may be a file
  return sd_bus_message_append(reply, "s", text);
}

int Tray::activate(sd_bus_message* message, void* self, sd_bus_error*)
{
  trayOf(self).options_.open();
  return sd_bus_reply_method_return(message, "");
}

int Tray::menuProperty(sd_bus*, const char*, const char*, const char* name, sd_bus_message* reply, void*, sd_bus_error*)
{
  return std::string_view(name) == "Version" ? sd_bus_message_append(reply, "u", uint32_t{2})
                                             : sd_bus_message_append(reply, "s", "normal");
}

// All properties, whichever were asked for: there are one or two of them.
int Tray::getLayout(sd_bus_message* message, void* self, sd_bus_error*)
{
  int parent = 0, depth = 0;
  int result = sd_bus_message_read(message, "ii", &parent, &depth);
  if (result < 0)
    return result;
  const auto items = trayMenu(trayOf(self).recording_);
  sd_bus_message* reply = nullptr;
  result = sd_bus_message_new_method_return(message, &reply);
  const auto add = [&result](auto&& step) {
    if (result >= 0)
      result = step();
  };
  add([&] { return sd_bus_message_append(reply, "u", uint32_t{1}); }); // entries only change their label
  if (parent == kRoot) {
    add([&] { return sd_bus_message_open_container(reply, 'r', "ia{sv}av"); });
    add([&] { return appendRoot(reply); });
    add([&] { return sd_bus_message_open_container(reply, 'a', "v"); });
    if (depth != 0)
      for (const TrayItem& item : items) {
        add([&] { return sd_bus_message_open_container(reply, 'v', "(ia{sv}av)"); });
        add([&] { return appendLeaf(reply, item); });
        add([&] { return sd_bus_message_close_container(reply); });
      }
    add([&] { return sd_bus_message_close_container(reply); });
    add([&] { return sd_bus_message_close_container(reply); });
  } else {
    const auto item = std::find_if(items.begin(), items.end(), [&](const TrayItem& one) { return one.id == parent; });
    add([&] { return item == items.end() ? -EINVAL : appendLeaf(reply, *item); });
  }
  add([&] { return sd_bus_send(nullptr, reply, nullptr); });
  sd_bus_message_unref(reply);
  return result;
}

int Tray::getGroupProperties(sd_bus_message* message, void* self, sd_bus_error*)
{
  const void* data = nullptr;
  size_t bytes = 0;
  int result = sd_bus_message_read_array(message, 'i', &data, &bytes);
  if (result < 0)
    return result;
  const auto* ids = static_cast<const int32_t*>(data);
  const size_t count = bytes / sizeof(*ids);
  const auto wanted = [&](int id) { return count == 0 || std::find(ids, ids + count, id) != ids + count; };
  sd_bus_message* reply = nullptr;
  result = sd_bus_message_new_method_return(message, &reply);
  const auto add = [&result](auto&& step) {
    if (result >= 0)
      result = step();
  };
  const auto entry = [&](auto&& append) {
    add([&] { return sd_bus_message_open_container(reply, 'r', "ia{sv}"); });
    add(append);
    add([&] { return sd_bus_message_close_container(reply); });
  };
  add([&] { return sd_bus_message_open_container(reply, 'a', "(ia{sv})"); });
  if (wanted(kRoot))
    entry([&] { return appendRoot(reply); });
  for (const TrayItem& item : trayMenu(trayOf(self).recording_))
    if (wanted(item.id))
      entry([&] { return appendEntry(reply, item); });
  add([&] { return sd_bus_message_close_container(reply); });
  add([&] { return sd_bus_send(nullptr, reply, nullptr); });
  sd_bus_message_unref(reply);
  return result;
}

int Tray::getProperty(sd_bus_message* message, void* self, sd_bus_error*)
{
  int id = 0;
  const char* name = nullptr;
  const int result = sd_bus_message_read(message, "is", &id, &name);
  if (result < 0)
    return result;
  const std::string_view which = name;
  if (id == kRoot && which == "children-display")
    return sd_bus_reply_method_return(message, "v", "s", "submenu");
  for (const TrayItem& item : trayMenu(trayOf(self).recording_))
    if (item.id == id && which == (item.label ? "label" : "type"))
      return sd_bus_reply_method_return(message, "v", "s", item.label ? item.label : "separator");
  return -EINVAL;
}

int Tray::event(sd_bus_message* message, void* self, sd_bus_error*)
{
  int id = 0;
  const char* what = nullptr;
  const int result = sd_bus_message_read(message, "is", &id, &what);
  if (result < 0)
    return result;
  if (std::string_view(what) == "clicked")
    runTrayItem(id, trayOf(self).options_);
  return sd_bus_reply_method_return(message, "");
}

int Tray::aboutToShow(sd_bus_message* message, void*, sd_bus_error*)
{
  return sd_bus_reply_method_return(message, "b", 0); // changes were announced when they happened
}

} // namespace shard::ui::platform

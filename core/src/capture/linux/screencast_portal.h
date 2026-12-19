// The D-Bus side of a desktop capture: asks org.freedesktop.portal.ScreenCast
// for one monitor and hands back the PipeWire connection it comes on. The
// portal shows the user a dialog unless a restore token repeats an earlier
// choice. One thread uses an object; its calls block.
#pragma once

#include "capture/linux/portal_protocol.h"

#include <functional>
#include <string>

struct sd_bus;
struct sd_bus_message;
struct sd_bus_slot;

namespace shard::capture {

class ScreencastPortal {
public:
  ScreencastPortal() = default;
  ~ScreencastPortal() { close(); }
  ScreencastPortal(const ScreencastPortal&) = delete;
  ScreencastPortal& operator=(const ScreencastPortal&) = delete;

  enum class Outcome { Granted, Denied, Failed, Cancelled };
  struct Cast {
    int fd = -1; // PipeWire connection, owned by the caller
    PortalStream stream;
  };
  // `cancelled` is asked a few times a second while the dialog is open.
  // `reason` is a code for capture.method when the outcome is Failed.
  Outcome open(const std::string& restoreToken, const std::function<bool()>& cancelled, Cast& cast,
               std::string& reason);
  // Ends the session, and with it the desktop's "screen is being shared" sign.
  void close();
  // Whether the desktop ended the session, for example because the user clicked
  // that sign.
  bool closedByDesktop();

private:
  using Arguments = std::function<int(sd_bus_message*)>;
  struct Reply;

  // Calls a method whose answer arrives as a Request::Response signal.
  // `options` appends the entries of the trailing a{sv}.
  Outcome request(const char* method, const Arguments& arguments, const Arguments& options,
                  const std::function<bool()>& cancelled, nlohmann::json& results, std::string& reason);
  int openRemote();
  uint32_t property(const char* name);

  sd_bus* bus_ = nullptr;
  sd_bus_slot* closedSlot_ = nullptr;
  std::string session_; // object path
  bool closed_ = false;
};

} // namespace shard::capture

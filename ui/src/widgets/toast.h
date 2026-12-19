// Short messages at the bottom right of the window.
#pragma once

#include <functional>
#include <string>

namespace shard::ui {

enum class ToastKind { Info, Ok, Error };

struct ToastAction {
  std::string label; // "Show"
  std::function<void()> run;
};

// Stays for 3.5 seconds, longer while the mouse is on it. Errors stay until
// they are dismissed. The same text again takes the place of the one that is
// there; with a fourth one the oldest goes. `detail` is a second, quieter line.
void toast(const std::string& text, ToastKind kind = ToastKind::Info, ToastAction action = {}, const std::string& detail = {});

} // namespace shard::ui

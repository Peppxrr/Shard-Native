// A small window with one line of text, for work that has to be done before the
// app's own window exists. Linux shows nothing.
#pragma once

#include <memory>
#include <string>

namespace shard::ui::platform {

class StartupNotice {
public:
  StartupNotice();
  ~StartupNotice();
  StartupNotice(const StartupNotice&) = delete;
  StartupNotice& operator=(const StartupNotice&) = delete;

  // It appears after half a second, so that quick work does not make it flash.
  void show(const std::string& title);
  void setText(const std::string& text);
  // Handles the window's events and moves its progress bar. Call it often.
  void pump();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace shard::ui::platform

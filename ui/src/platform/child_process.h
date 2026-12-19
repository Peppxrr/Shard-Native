// Child processes with piped output, for the capture core and its helpers.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace shard::ui::platform {

struct ChildOptions {
  std::string executable; // absolute path
  std::vector<std::string> args;
  std::vector<std::pair<std::string, std::string>> environment; // added to ours
  // Keep a pipe to the child's stdin. The core's supervisor treats its end of
  // file as "the app is gone" and ends the whole process tree.
  bool pipeStdin = false;
  // Linux: the kernel sends the child SIGTERM when the thread that started it
  // ends, which covers a crash of this process.
  bool dieWithParent = false;
};

// Called on reader threads of the child, never concurrently for one stream.
struct ChildEvents {
  std::function<void(std::string_view)> onStdout;
  std::function<void(std::string_view)> onStderr;
  // Last event, after both streams ended, so no output is ever lost.
  std::function<void(int exitCode)> onExit;
};

class Child {
public:
  // Detaches from the process; it keeps running. No event arrives afterwards.
  virtual ~Child() = default;
  virtual uint32_t pid() const = 0;
  // False when the pipe is closed. Never blocks for long: control words only.
  virtual bool writeStdin(std::string_view text) = 0;
  // `force` false asks politely where the platform can (SIGTERM on Linux; on
  // Windows there is no equivalent and nothing happens).
  virtual void terminate(bool force) = 0;

  static std::unique_ptr<Child> spawn(const ChildOptions& options, ChildEvents events, std::string& error);
};

} // namespace shard::ui::platform

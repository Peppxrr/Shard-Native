// The worker as a child process: pipes, no console window, and it never
// outlives this process. Implemented in windows/ and linux/.
#pragma once

#include <memory>
#include <string>

namespace shard::exporter {

class ChildProcess {
public:
  // Starts `executable` (UTF-8) with one optional plain argument. Keep the
  // calling thread alive as long as the child: on Linux its end ends the child.
  static std::unique_ptr<ChildProcess> start(const std::string& executable, const std::string& argument,
                                             std::string& error);
  // Kills the process if it still runs.
  virtual ~ChildProcess() = default;

  virtual bool write(const std::string& text) = 0;
  // Blocking; 0 at the end. One thread per stream.
  virtual int readOutput(char* buffer, int size) = 0;
  virtual int readError(char* buffer, int size) = 0;
  // Any thread.
  virtual void kill() = 0;
  // Waits for the end and returns the exit code.
  virtual int wait() = 0;
};

} // namespace shard::exporter

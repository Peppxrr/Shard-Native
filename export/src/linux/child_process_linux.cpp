#include "../child_process.h"

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <mutex>
#include <utility>

namespace shard::exporter {

namespace {

void closeFd(int& fd)
{
  if (fd >= 0)
    ::close(fd);
  fd = -1;
}

class LinuxChild final : public ChildProcess {
public:
  ~LinuxChild() override
  {
    kill();
    wait();
    closeFd(input);
    closeFd(output);
    closeFd(error);
  }
  bool write(const std::string& text) override
  {
    size_t done = 0;
    while (done < text.size()) {
      // A socket, so a dead worker gives an error here and not a SIGPIPE.
      const ssize_t count = ::send(input, text.data() + done, text.size() - done, MSG_NOSIGNAL);
      if (count < 0 && errno == EINTR)
        continue;
      if (count <= 0)
        return false;
      done += static_cast<size_t>(count);
    }
    return true;
  }
  int readOutput(char* buffer, int size) override { return read(output, buffer, size); }
  int readError(char* buffer, int size) override { return read(error, buffer, size); }
  void kill() override
  {
    std::lock_guard lock(mutex);
    if (!reaped)
      ::kill(pid, SIGKILL);
  }
  int wait() override
  {
    // Waits without reaping first, so kill() never hits a reused pid.
    siginfo_t info{};
    while (!reaped && ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {
    }
    std::lock_guard lock(mutex);
    if (!reaped) {
      int status = 0;
      ::waitpid(pid, &status, 0);
      reaped = true;
      code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }
    return code;
  }

  pid_t pid = -1;
  int input = -1, output = -1, error = -1;

private:
  static int read(int fd, char* buffer, int size)
  {
    for (;;) {
      const ssize_t count = ::read(fd, buffer, static_cast<size_t>(size));
      if (count < 0 && errno == EINTR)
        continue;
      return count > 0 ? static_cast<int>(count) : 0;
    }
  }

  std::mutex mutex;
  bool reaped = false;
  int code = 1;
};

} // namespace

std::unique_ptr<ChildProcess> ChildProcess::start(const std::string& executable, const std::string& argument,
                                                  std::string& error)
{
  int input[2] = {-1, -1}, output[2] = {-1, -1}, errors[2] = {-1, -1}, started[2] = {-1, -1};
  const auto closeAll = [&] {
    for (int* pair : {input, output, errors, started}) {
      closeFd(pair[0]);
      closeFd(pair[1]);
    }
  };
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, input) < 0 || ::pipe2(output, O_CLOEXEC) < 0 ||
      ::pipe2(errors, O_CLOEXEC) < 0 || ::pipe2(started, O_CLOEXEC) < 0) {
    error = std::string("Could not create a pipe: ") + std::strerror(errno);
    closeAll();
    return nullptr;
  }
  char* arguments[] = {const_cast<char*>(executable.c_str()),
                       argument.empty() ? nullptr : const_cast<char*>(argument.c_str()), nullptr};
  const pid_t parent = ::getpid();
  const pid_t pid = ::fork();
  if (pid == 0) {
    // Only async-signal-safe calls from here to exec.
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (::getppid() != parent)
      ::_exit(127);
    ::dup2(input[1], STDIN_FILENO);
    ::dup2(output[1], STDOUT_FILENO);
    ::dup2(errors[1], STDERR_FILENO);
    ::execv(executable.c_str(), arguments);
    const int code = errno;
    [[maybe_unused]] const ssize_t count = ::write(started[1], &code, sizeof code);
    ::_exit(127);
  }
  if (pid < 0) {
    error = std::string("Could not start the export worker: ") + std::strerror(errno);
    closeAll();
    return nullptr;
  }
  auto child = std::make_unique<LinuxChild>();
  child->pid = pid;
  child->input = std::exchange(input[0], -1);
  child->output = std::exchange(output[0], -1);
  child->error = std::exchange(errors[0], -1);
  closeFd(started[1]);
  int code = 0;
  ssize_t count = 0;
  do {
    count = ::read(started[0], &code, sizeof code); // nothing once exec succeeded
  } while (count < 0 && errno == EINTR);
  closeAll();
  if (count > 0) {
    error = std::string("Could not start the export worker: ") + std::strerror(code);
    return nullptr;
  }
  return child;
}

} // namespace shard::exporter

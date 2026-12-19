#include "platform/child_process.h"

#include "platform/threads.h"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace shard::ui::platform {

void setThreadName(const std::string& name)
{
  pthread_setname_np(pthread_self(), name.substr(0, 15).c_str()); // kernel limit
}

uint32_t currentProcessId()
{
  return static_cast<uint32_t>(getpid());
}

namespace {

class LinuxChild final : public Child {
public:
  struct Shared {
    pid_t pid = -1;
    int out = -1;
    int err = -1;
    // Serialises events and signals against detaching and reaping; recursive
    // because an event may destroy the Child.
    std::recursive_mutex mutex;
    ChildEvents events;
    bool detached = false;
    bool reaped = false; // the pid may belong to someone else now
  };

  LinuxChild(std::shared_ptr<Shared> shared, int in) : shared_(std::move(shared)), stdin_(in)
  {
    std::thread([state = shared_] { watch(*state); }).detach();
  }

  ~LinuxChild() override
  {
    if (stdin_ >= 0)
      close(stdin_);
    const std::lock_guard lock(shared_->mutex);
    shared_->detached = true;
  }

  uint32_t pid() const override { return static_cast<uint32_t>(shared_->pid); }

  bool writeStdin(std::string_view text) override
  {
    return stdin_ >= 0 && send(text);
  }

  void terminate(bool force) override
  {
    const std::lock_guard lock(shared_->mutex);
    if (!shared_->reaped)
      kill(shared_->pid, force ? SIGKILL : SIGTERM);
  }

private:
  bool send(std::string_view text)
  {
    // A closed pipe must be an error, not a SIGPIPE that ends the app.
    sigset_t pipeSignal, previous;
    sigemptyset(&pipeSignal);
    sigaddset(&pipeSignal, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipeSignal, &previous);
    const bool ok = write(stdin_, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    if (!ok && errno == EPIPE) {
      const timespec none{};
      sigtimedwait(&pipeSignal, nullptr, &none);
    }
    pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    return ok;
  }

  static void watch(Shared& state)
  {
    setThreadName("child process");
    pollfd fds[] = {{state.out, POLLIN, 0}, {state.err, POLLIN, 0}};
    int open = 2;
    int status = 0;
    bool exited = false;
    char buffer[16384];
    while (open) {
      // After the child ended, only drain what is already there: a
      // grandchild can keep the pipes open for as long as it lives.
      const int ready = poll(fds, 2, exited ? 200 : 500);
      if (!ready && exited)
        break;
      for (int i = 0; i < 2; ++i) {
        if (fds[i].fd < 0 || !fds[i].revents)
          continue;
        const ssize_t size = read(fds[i].fd, buffer, sizeof(buffer));
        if (size > 0) {
          const std::lock_guard lock(state.mutex);
          const auto& handler = i ? state.events.onStderr : state.events.onStdout;
          if (!state.detached && handler)
            handler(std::string_view(buffer, static_cast<size_t>(size)));
        } else if (size == 0 || errno != EINTR) {
          fds[i].fd = -1;
          --open;
        }
      }
      if (!exited)
        exited = reap(state, status, WNOHANG);
    }
    if (!exited)
      reap(state, status, 0);
    close(state.out);
    close(state.err);
    const std::lock_guard lock(state.mutex);
    if (!state.detached && state.events.onExit)
      state.events.onExit(WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status));
  }

  static bool reap(Shared& state, int& status, int flags)
  {
    siginfo_t info{};
    // Wait without reaping first, so terminate() never signals a reused pid.
    while (waitid(P_PID, static_cast<id_t>(state.pid), &info, WEXITED | WNOWAIT | (flags ? WNOHANG : 0)) < 0)
      if (errno != EINTR)
        return true;
    if (!info.si_pid)
      return false;
    const std::lock_guard lock(state.mutex);
    waitpid(state.pid, &status, 0);
    state.reaped = true;
    return true;
  }

  std::shared_ptr<Shared> shared_;
  int stdin_;
};

} // namespace

std::unique_ptr<Child> Child::spawn(const ChildOptions& options, ChildEvents events, std::string& error)
{
  int in[2] = {-1, -1}, out[2] = {-1, -1}, err[2] = {-1, -1}, failed[2] = {-1, -1};
  const auto closeAll = [&] {
    for (int* pair : {in, out, err, failed})
      for (int i = 0; i < 2; ++i)
        if (pair[i] >= 0)
          close(pair[i]);
  };
  if (pipe2(out, O_CLOEXEC) || pipe2(err, O_CLOEXEC) || pipe2(failed, O_CLOEXEC) ||
      (options.pipeStdin && pipe2(in, O_CLOEXEC))) {
    error = std::strerror(errno);
    closeAll();
    return nullptr;
  }

  // Everything that allocates happens before fork: the child of a threaded
  // process may only use async-signal-safe calls.
  std::vector<std::string> strings = {options.executable};
  strings.insert(strings.end(), options.args.begin(), options.args.end());
  std::vector<char*> argv;
  for (auto& text : strings)
    argv.push_back(text.data());
  argv.push_back(nullptr);
  std::map<std::string, std::string> environment;
  for (char** entry = environ; *entry; ++entry) {
    const std::string text = *entry;
    const size_t equals = text.find('=');
    if (equals != std::string::npos)
      environment[text.substr(0, equals)] = text.substr(equals + 1);
  }
  for (const auto& [name, value] : options.environment)
    environment[name] = value;
  std::vector<std::string> environmentText;
  for (const auto& [name, value] : environment)
    environmentText.push_back(name + "=" + value);
  std::vector<char*> envp;
  for (auto& text : environmentText)
    envp.push_back(text.data());
  envp.push_back(nullptr);

  const pid_t parent = getpid();
  const pid_t pid = fork();
  if (pid < 0) {
    error = std::strerror(errno);
    closeAll();
    return nullptr;
  }
  if (pid == 0) {
    const int input = options.pipeStdin ? in[0] : open("/dev/null", O_RDONLY | O_CLOEXEC);
    dup2(input, STDIN_FILENO);
    dup2(out[1], STDOUT_FILENO);
    dup2(err[1], STDERR_FILENO);
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    if (options.dieWithParent) {
      prctl(PR_SET_PDEATHSIG, SIGTERM);
      if (getppid() != parent) // the parent died before the call above
        _exit(127);
    }
    execve(argv[0], argv.data(), envp.data());
    const int code = errno;
    [[maybe_unused]] const ssize_t written = write(failed[1], &code, sizeof(code));
    _exit(127);
  }
  close(failed[1]);
  failed[1] = -1;
  int code = 0;
  if (read(failed[0], &code, sizeof(code)) == sizeof(code)) {
    waitpid(pid, nullptr, 0);
    error = std::strerror(code);
    closeAll();
    return nullptr;
  }
  auto shared = std::make_shared<LinuxChild::Shared>();
  shared->pid = pid;
  shared->out = std::exchange(out[0], -1);
  shared->err = std::exchange(err[0], -1);
  shared->events = std::move(events);
  const int ourIn = std::exchange(in[1], -1);
  closeAll();
  return std::make_unique<LinuxChild>(std::move(shared), ourIn);
}

} // namespace shard::ui::platform

#include "platform/child_process.h"

#include "platform/threads.h"
#include "platform/windows/win_util.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <thread>

namespace shard::ui::platform {

namespace {

std::wstring quoteArgument(const std::wstring& arg)
{
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos)
    return arg;
  std::wstring out = L"\"";
  size_t backslashes = 0;
  for (const wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    // Backslashes are literal unless a quote follows them.
    out.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
    backslashes = 0;
    out.push_back(c);
  }
  out.append(backslashes * 2, L'\\');
  out.push_back(L'"');
  return out;
}

std::wstring environmentBlock(const std::vector<std::pair<std::string, std::string>>& extra)
{
  struct NoCase {
    bool operator()(const std::wstring& a, const std::wstring& b) const
    {
      return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
  };
  std::map<std::wstring, std::wstring, NoCase> values;
  if (wchar_t* block = GetEnvironmentStringsW()) {
    for (const wchar_t* entry = block; *entry; entry += wcslen(entry) + 1) {
      const std::wstring text = entry;
      const size_t equals = text.find(L'=', 1); // "=C:=C:\..." entries start with '='
      if (equals != std::wstring::npos)
        values[text.substr(0, equals)] = text.substr(equals + 1);
    }
    FreeEnvironmentStringsW(block);
  }
  for (const auto& [name, value] : extra)
    values[widen(name)] = widen(value);
  std::wstring out;
  for (const auto& [name, value] : values) {
    out += name + L"=" + value;
    out.push_back(L'\0');
  }
  out.push_back(L'\0');
  return out;
}

class WindowsChild final : public Child {
public:
  // Reader and wait threads own this block, so the Child can go away first.
  struct Shared {
    Handle process;
    Handle out;
    Handle err;
    // Serialises events against detaching; recursive because an event may
    // destroy the Child.
    std::recursive_mutex mutex;
    ChildEvents events;
    bool detached = false;
  };

  WindowsChild(std::shared_ptr<Shared> shared, Handle in, uint32_t pid)
      : shared_(std::move(shared)), stdin_(std::move(in)), pid_(pid)
  {
    std::thread([state = shared_] { watch(state); }).detach();
  }

  ~WindowsChild() override
  {
    const std::lock_guard lock(shared_->mutex);
    shared_->detached = true;
  }

  uint32_t pid() const override { return pid_; }

  bool writeStdin(std::string_view text) override
  {
    DWORD written = 0;
    return stdin_ && WriteFile(stdin_.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
           written == text.size();
  }

  void terminate(bool force) override
  {
    if (force)
      TerminateProcess(shared_->process.get(), 1);
  }

private:
  static void watch(const std::shared_ptr<Shared>& state)
  {
    setThreadName("child process");
    std::thread output([state] { read(*state, state->out, &ChildEvents::onStdout); });
    std::thread errors([state] { read(*state, state->err, &ChildEvents::onStderr); });
    WaitForSingleObject(state->process.get(), INFINITE);
    for (std::thread* reader : {&output, &errors}) {
      // A grandchild can keep the pipes open after the child ended. Give the
      // remaining output a moment, then stop waiting for it.
      if (WaitForSingleObject(reader->native_handle(), 3000) == WAIT_TIMEOUT)
        do
          CancelSynchronousIo(reader->native_handle());
        while (WaitForSingleObject(reader->native_handle(), 50) == WAIT_TIMEOUT);
      reader->join();
    }
    DWORD code = 1;
    GetExitCodeProcess(state->process.get(), &code);
    const std::lock_guard lock(state->mutex);
    if (!state->detached && state->events.onExit)
      state->events.onExit(static_cast<int>(code));
  }

  static void read(Shared& state, const Handle& pipe, std::function<void(std::string_view)> ChildEvents::*handler)
  {
    char buffer[16384];
    DWORD size = 0;
    while (ReadFile(pipe.get(), buffer, sizeof(buffer), &size, nullptr) && size) {
      const std::lock_guard lock(state.mutex);
      if (!state.detached && state.events.*handler)
        (state.events.*handler)(std::string_view(buffer, size));
    }
  }

  std::shared_ptr<Shared> shared_;
  Handle stdin_;
  uint32_t pid_;
};

} // namespace

std::unique_ptr<Child> Child::spawn(const ChildOptions& options, ChildEvents events, std::string& error)
{
  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  Handle childIn, childOut, childErr, ourIn;
  auto shared = std::make_shared<WindowsChild::Shared>();
  const auto pipe = [&](Handle& readEnd, Handle& writeEnd, bool weRead) {
    HANDLE read = nullptr, write = nullptr;
    if (!CreatePipe(&read, &write, &inherit, 1 << 16))
      return false;
    readEnd = Handle(read);
    writeEnd = Handle(write);
    SetHandleInformation(weRead ? read : write, HANDLE_FLAG_INHERIT, 0);
    return true;
  };
  bool ok = pipe(shared->out, childOut, true) && pipe(shared->err, childErr, true);
  if (ok && options.pipeStdin)
    ok = pipe(childIn, ourIn, false);
  else if (ok)
    childIn = Handle(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr));
  if (!ok || !childIn) {
    error = windowsError(GetLastError());
    return nullptr;
  }

  // Only these three handles: the app holds pipes to other children, and an
  // inherited copy would keep those pipes open after their owner is gone.
  HANDLE handles[] = {childIn.get(), childOut.get(), childErr.get()};
  SIZE_T attributeSize = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeSize);
  std::vector<uint8_t> attributeMemory(attributeSize);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeMemory.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &attributeSize) ||
      !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr,
                                 nullptr)) {
    error = windowsError(GetLastError());
    return nullptr;
  }

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = childIn.get();
  startup.StartupInfo.hStdOutput = childOut.get();
  startup.StartupInfo.hStdError = childErr.get();
  startup.lpAttributeList = attributes;

  const std::wstring executable = std::filesystem::path(widen(options.executable)).make_preferred().wstring();
  std::wstring command = quoteArgument(executable);
  for (const auto& arg : options.args)
    command += L" " + quoteArgument(widen(arg));
  std::wstring environment = options.environment.empty() ? std::wstring() : environmentBlock(options.environment);
  const std::wstring directory = std::filesystem::path(executable).parent_path().wstring();

  PROCESS_INFORMATION process{};
  const BOOL created =
      CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                     CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                     environment.empty() ? nullptr : environment.data(), directory.empty() ? nullptr : directory.c_str(),
                     &startup.StartupInfo, &process);
  const DWORD failure = GetLastError();
  DeleteProcThreadAttributeList(attributes);
  if (!created) {
    error = windowsError(failure);
    return nullptr;
  }
  CloseHandle(process.hThread);
  shared->process = Handle(process.hProcess);
  shared->events = std::move(events);
  // Our copies of the child's ends must close, or the pipes never end.
  childIn.reset();
  childOut.reset();
  childErr.reset();
  return std::make_unique<WindowsChild>(std::move(shared), std::move(ourIn), process.dwProcessId);
}

} // namespace shard::ui::platform

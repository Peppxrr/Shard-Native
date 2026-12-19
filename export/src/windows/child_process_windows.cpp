#include "../child_process.h"

#include <windows.h>

#include <vector>

namespace shard::exporter {

namespace {

std::wstring widen(const std::string& text)
{
  const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
  std::wstring result(static_cast<size_t>(length), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), length);
  return result;
}

class Handle {
public:
  Handle() = default;
  ~Handle() { reset(); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  HANDLE get() const { return handle_; }
  HANDLE* put()
  {
    reset();
    return &handle_;
  }
  void reset()
  {
    if (handle_ && handle_ != INVALID_HANDLE_VALUE)
      CloseHandle(handle_);
    handle_ = nullptr;
  }

private:
  HANDLE handle_ = nullptr;
};

class WindowsChild final : public ChildProcess {
public:
  ~WindowsChild() override
  {
    kill();
    if (process.get())
      WaitForSingleObject(process.get(), 5000);
  }
  bool write(const std::string& text) override
  {
    size_t done = 0;
    while (done < text.size()) {
      DWORD written = 0;
      if (!WriteFile(input.get(), text.data() + done, static_cast<DWORD>(text.size() - done), &written, nullptr))
        return false;
      done += written;
    }
    return true;
  }
  int readOutput(char* buffer, int size) override { return read(output.get(), buffer, size); }
  int readError(char* buffer, int size) override { return read(error.get(), buffer, size); }
  void kill() override
  {
    if (process.get())
      TerminateProcess(process.get(), 1);
  }
  int wait() override
  {
    WaitForSingleObject(process.get(), INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(process.get(), &code);
    return static_cast<int>(code);
  }

  Handle process, job, input, output, error;

private:
  static int read(HANDLE pipe, char* buffer, int size)
  {
    DWORD count = 0;
    return ReadFile(pipe, buffer, static_cast<DWORD>(size), &count, nullptr) ? static_cast<int>(count) : 0;
  }
};

} // namespace

std::unique_ptr<ChildProcess> ChildProcess::start(const std::string& executable, const std::string& argument,
                                                  std::string& error)
{
  auto child = std::make_unique<WindowsChild>();
  SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
  Handle childInput, childOutput, childError;
  if (!CreatePipe(childInput.put(), child->input.put(), &inherit, 0) ||
      !CreatePipe(child->output.put(), childOutput.put(), &inherit, 0) ||
      !CreatePipe(child->error.put(), childError.put(), &inherit, 0)) {
    error = "Could not create a pipe";
    return nullptr;
  }
  for (const HANDLE own : {child->input.get(), child->output.get(), child->error.get()})
    SetHandleInformation(own, HANDLE_FLAG_INHERIT, 0);

  // Only these three handles go to the child, whatever else is inheritable in
  // this process at the moment.
  HANDLE passed[] = {childInput.get(), childOutput.get(), childError.get()};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<uint8_t> storage(size);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) {
    error = "Could not prepare the export worker";
    return nullptr;
  }
  UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, passed, sizeof passed, nullptr, nullptr);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = passed[0];
  startup.StartupInfo.hStdOutput = passed[1];
  startup.StartupInfo.hStdError = passed[2];
  startup.lpAttributeList = attributes;

  const std::wstring path = widen(executable);
  std::wstring command = L"\"" + path + L"\"";
  if (!argument.empty())
    command += L" " + widen(argument);
  PROCESS_INFORMATION started{};
  // Suspended until it is in the job: it must not outlive this process even
  // if that ends right now.
  const BOOL created = CreateProcessW(
      path.c_str(), command.data(), nullptr, nullptr, TRUE,
      CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
      nullptr, &startup.StartupInfo, &started);
  const DWORD code = GetLastError();
  DeleteProcThreadAttributeList(attributes);
  if (!created) {
    error = "Could not start the export worker (error " + std::to_string(code) + ")";
    return nullptr;
  }
  *child->process.put() = started.hProcess;
  *child->job.put() = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (child->job.get()) {
    SetInformationJobObject(child->job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits);
    AssignProcessToJobObject(child->job.get(), started.hProcess);
  }
  ResumeThread(started.hThread);
  CloseHandle(started.hThread);
  return child;
}

} // namespace shard::exporter

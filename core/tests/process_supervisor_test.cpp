// The supervisor that wraps shardcore: it reports readiness, passes the core's
// exit code on, and ends the whole process tree when the core ends, when the
// parent asks for it, or when the parent is gone.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

int g_failures = 0;
std::wstring g_fixture;

void check(bool ok, const char* what)
{
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok)
    ++g_failures;
}

struct Handle {
  HANDLE value = nullptr;
  Handle() = default;
  explicit Handle(HANDLE handle) : value(handle) {}
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  ~Handle() { reset(); }
  void reset()
  {
    if (value && value != INVALID_HANDLE_VALUE)
      CloseHandle(value);
    value = nullptr;
  }
};

// The fixture: a supervisor whose supervised child starts a "leaf" process
// that sleeps forever, prints "LEAF <pid>" and then exits with 17 (or hangs).
struct Run {
  Handle process;
  Handle input;  // our end of the supervisor's stdin
  Handle output; // our end of its stdout
  Handle job;    // ends everything if a check fails half-way
  std::string text;

  explicit Run(const wchar_t* argument)
  {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE childInput = nullptr, childOutput = nullptr, readEnd = nullptr, writeEnd = nullptr;
    CreatePipe(&childInput, &writeEnd, &inherit, 0);
    CreatePipe(&readEnd, &childOutput, &inherit, 0);
    SetHandleInformation(writeEnd, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    input.value = writeEnd;
    output.value = readEnd;
    job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    std::wstring command = L"\"" + g_fixture + L"\"";
    if (argument && *argument)
      command += L" " + std::wstring(argument);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = childInput;
    startup.hStdOutput = childOutput;
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION info{};
    if (CreateProcessW(g_fixture.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                       nullptr, nullptr, &startup, &info)) {
      AssignProcessToJobObject(job.value, info.hProcess);
      ResumeThread(info.hThread);
      CloseHandle(info.hThread);
      process.value = info.hProcess;
    }
    CloseHandle(childInput);
    CloseHandle(childOutput);
  }

  // Reads stdout until `marker` has arrived or the pipe ends.
  bool readUntil(const char* marker)
  {
    char buffer[256];
    DWORD read = 0;
    while (text.find(marker) == std::string::npos) {
      if (!ReadFile(output.value, buffer, sizeof(buffer), &read, nullptr) || read == 0)
        return false;
      text.append(buffer, read);
    }
    return true;
  }

  DWORD leaf() const
  {
    const auto at = text.find("LEAF ");
    return at == std::string::npos ? 0 : static_cast<DWORD>(std::strtoul(text.c_str() + at + 5, nullptr, 10));
  }

  // Exit code, or -1 when it did not end in time.
  long finish(DWORD timeoutMs = 10000) const
  {
    if (WaitForSingleObject(process.value, timeoutMs) != WAIT_OBJECT_0)
      return -1;
    DWORD code = 0;
    GetExitCodeProcess(process.value, &code);
    return static_cast<long>(code);
  }
};

// True while a process with this id runs the fixture.
bool fixtureRunning(DWORD pid)
{
  if (!pid)
    return false;
  Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = Process32FirstW(snapshot.value, &entry); more; more = Process32NextW(snapshot.value, &entry))
    if (entry.th32ProcessID == pid)
      return _wcsicmp(entry.szExeFile, L"shard_process_supervisor_fixture.exe") == 0;
  return false;
}

bool leafGone(DWORD pid)
{
  for (int i = 0; i < 100 && fixtureRunning(pid); ++i)
    Sleep(50);
  return !fixtureRunning(pid);
}

void normalExit()
{
  Run run(L"");
  check(run.readUntil("SUPERVISOR READY\n"), "normal: the supervisor says it is ready first");
  check(run.text.rfind("SUPERVISOR READY\n", 0) == 0, "normal: nothing comes before the ready line");
  check(run.readUntil("\n") && run.readUntil("LEAF "), "normal: the child's output passes through");
  run.readUntil("\n");
  const DWORD leaf = run.leaf();
  check(run.finish() == 17, "normal: the child's exit code is the supervisor's");
  check(leafGone(leaf), "normal: processes the child left behind end with it");
}

void parentAsks()
{
  Run run(L"--hang");
  run.readUntil("LEAF ");
  run.readUntil("\n");
  const DWORD leaf = run.leaf();
  check(leaf != 0 && fixtureRunning(leaf), "asked: the tree is running");
  DWORD written = 0;
  WriteFile(run.input.value, "terminate\n", 10, &written, nullptr);
  check(run.finish() == 1, "asked: data on stdin ends the tree (exit code 1)");
  check(leafGone(leaf), "asked: the whole tree is gone");
}

void parentGone()
{
  Run run(L"--hang");
  run.readUntil("LEAF ");
  run.readUntil("\n");
  const DWORD leaf = run.leaf();
  run.input.reset(); // as if the UI had crashed
  check(run.finish() == 1, "parent gone: a broken stdin ends the tree (exit code 1)");
  check(leafGone(leaf), "parent gone: the whole tree is gone");
}

void setupFails()
{
  Run run(L"--fail-setup");
  check(run.finish() == 125, "setup failure: exit code 125");
}

} // namespace

int main()
{
  // CTest names the fixture; it sits next to this test otherwise.
  wchar_t path[32768];
  if (GetEnvironmentVariableW(L"SHARD_SUPERVISOR_FIXTURE", path, 32768) - 1u < 32767u) {
    g_fixture = path;
  } else {
    const DWORD length = GetModuleFileNameW(nullptr, path, 32768);
    g_fixture.assign(path, length);
    g_fixture = g_fixture.substr(0, g_fixture.find_last_of(L"\\/") + 1) + L"shard_process_supervisor_fixture.exe";
  }
  normalExit();
  parentAsks();
  parentGone();
  setupFails();
  std::printf("%d failures\n", g_failures);
  return g_failures ? 1 : 0;
}

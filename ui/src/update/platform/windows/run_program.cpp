#include "run_program.h"

#include "text.h"

namespace shard::update {

namespace {

class Process final : public RunningProgram {
public:
  explicit Process(HANDLE handle) : handle_(handle) {}
  ~Process() override { CloseHandle(handle_); }
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;

  std::optional<int> wait(std::chrono::milliseconds limit) override
  {
    DWORD code = 0;
    if (WaitForSingleObject(handle_, static_cast<DWORD>(limit.count())) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(handle_, &code))
      return std::nullopt;
    return static_cast<int>(code);
  }

private:
  HANDLE handle_;
};

} // namespace

std::wstring programCommandLine(const std::filesystem::path& program, const std::vector<std::string>& arguments)
{
  std::wstring command = quoted(program.wstring());
  for (const std::string& argument : arguments) {
    const std::wstring text = wide(argument);
    command += L' ';
    if (argument.starts_with("_?=") || text.find_first_of(L" \t\"") == std::wstring::npos) {
      command += text;
    } else {
      // Our arguments never contain quotes; a space is the only reason here.
      command += quoted(text);
    }
  }
  return command;
}

std::unique_ptr<RunningProgram> startProgram(const std::filesystem::path& program,
                                             const std::vector<std::string>& arguments)
{
  std::wstring command = programCommandLine(program, arguments);
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                      &startup, &process))
    return nullptr;
  CloseHandle(process.hThread);
  return std::make_unique<Process>(process.hProcess);
}

std::optional<int> runProgram(const std::filesystem::path& program, const std::vector<std::string>& arguments,
                              std::chrono::milliseconds limit)
{
  const auto process = startProgram(program, arguments);
  return process ? process->wait(limit) : std::nullopt;
}

} // namespace shard::update

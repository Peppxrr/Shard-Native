// Runs all suites, or the one named on the command line.
#include "tests.h"

#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

#include "services/text.h"

#include <thread>

std::string servicestest::testExecutable()
{
#ifdef _WIN32
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  return shard::ui::services::fromPath(path);
#else
  return shard::ui::services::fromPath(std::filesystem::read_symlink("/proc/self/exe"));
#endif
}

bool servicestest::waitForProcessEnd(uint32_t pid, std::chrono::milliseconds timeout)
{
#ifdef _WIN32
  const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
  if (!process)
    return true;
  const bool ended = WaitForSingleObject(process, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
  CloseHandle(process);
  return ended;
#else
  for (const auto end = std::chrono::steady_clock::now() + timeout; std::chrono::steady_clock::now() < end;) {
    if (kill(static_cast<pid_t>(pid), 0))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
#endif
}

int main(int argc, char** argv)
{
  if (const auto code = servicestest::runAsFakeCore(argc, argv))
    return *code;
  struct Suite {
    const char* name;
    void (*run)();
  };
  static constexpr Suite kSuites[] = {
      {"facade", servicestest::runFacadeTests},
      {"core", servicestest::runCoreTests},
      {"diagnostics", servicestest::runDiagnosticsTests},
      {"capture", servicestest::runCaptureTests},
      {"library", servicestest::runLibraryTests},
      {"own-files", servicestest::runOwnFilesTests},
      {"settings", servicestest::runSettingsTests},
      {"hotkeys", servicestest::runHotkeysTests},
      {"desktop", servicestest::runDesktopTests},
      {"icons", servicestest::runIconTests}, // also alone: it shows nothing
      {"app", servicestest::runAppTests},
  };
  for (const auto& suite : kSuites) {
    if (argc > 1 && std::strcmp(argv[1], suite.name) != 0)
      continue;
    const int failures = shardtest::gFailures;
    try {
      suite.run();
    } catch (const std::exception& e) {
      shardtest::reportFailure(suite.name, 0, std::string("unexpected exception: ") + e.what());
    }
    std::printf("%-12s %s\n", suite.name, shardtest::gFailures == failures ? "ok" : "FAILED");
    std::fflush(stdout);
  }
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

#pragma once

#include <cstdio>
#include <filesystem>
#include <functional>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <crtdbg.h>
#include <cstdlib>
// Not windows.h: its macros would reach every test.
extern "C" __declspec(dllimport) unsigned int __stdcall SetErrorMode(unsigned int mode);
#endif

namespace shardtest {

// A test that fails hard ends with a message. Windows would open a dialog on the
// screen of whoever uses the PC, and the test would wait for a click.
inline const bool gWithoutDialogs = [] {
#ifdef _WIN32
  SetErrorMode(0x0001 | 0x0002); // SEM_FAILCRITICALERRORS, SEM_NOGPFAULTERRORBOX; programs it starts inherit them
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  for ([[maybe_unused]] const int kind : {_CRT_ASSERT, _CRT_ERROR}) {
    _CrtSetReportMode(kind, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(kind, _CRTDBG_FILE_STDERR);
  }
  _set_error_mode(_OUT_TO_STDERR);
#endif
  return true;
}();

inline int gChecks = 0;
inline int gFailures = 0;

inline void reportFailure(const char* file, int line, const std::string& message)
{
  ++gFailures;
  std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, message.c_str());
}

template <class T>
concept Streamable = requires(std::ostream& os, const T& value) { os << value; };

template <class T>
inline std::string toString(const T& value)
{
  if constexpr (Streamable<T>) {
    std::ostringstream out;
    out << value;
    return out.str();
  } else {
    return "<value>";
  }
}
inline std::string toString(bool value)
{
  return value ? "true" : "false";
}
inline std::string toString(const std::string& value)
{
  return "\"" + value + "\"";
}

inline void check(bool condition, const char* expression, const char* file, int line)
{
  ++gChecks;
  if (!condition)
    reportFailure(file, line, std::string("expected ") + expression);
}

template <class A, class B>
inline void checkEq(const A& actual, const B& expected, const char* actualExpr, const char* expectedExpr, const char* file,
                    int line)
{
  ++gChecks;
  if (!(actual == expected))
    reportFailure(file, line, std::string(actualExpr) + " == " + expectedExpr + " (actual " + toString(actual) +
                                  ", expected " + toString(expected) + ")");
}

template <class Fn>
inline void checkThrows(Fn&& fn, const char* expression, const char* file, int line, const char* messagePart = nullptr)
{
  ++gChecks;
  try {
    fn();
  } catch (const std::exception& e) {
    if (messagePart && std::string(e.what()).find(messagePart) == std::string::npos) {
      reportFailure(file, line, std::string("exception for ") + expression + " was \"" + e.what() +
                                    "\", expected substring \"" + messagePart + "\"");
    }
    return;
  } catch (...) {
    return;
  }
  reportFailure(file, line, std::string("expected throw: ") + expression);
}

#define CHECK(expr) ::shardtest::check((expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected) ::shardtest::checkEq((actual), (expected), #actual, #expected, __FILE__, __LINE__)
#define CHECK_THROWS(expr) ::shardtest::checkThrows([&] { expr; }, #expr, __FILE__, __LINE__)
#define CHECK_THROWS_MSG(expr, part) ::shardtest::checkThrows([&] { expr; }, #expr, __FILE__, __LINE__, part)

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const std::string& prefix = "shard-test-")
  {
    std::random_device rd;
    std::mt19937_64 gen(rd());
    path = std::filesystem::temp_directory_path() / (prefix + std::to_string(gen()));
    std::filesystem::create_directories(path);
  }
  ~TempDir()
  {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
};

inline std::string readFile(const std::filesystem::path& path)
{
  FILE* file = std::fopen(path.string().c_str(), "rb");
  if (!file)
    throw std::runtime_error("cannot open " + path.string());
  std::string content;
  char buffer[4096];
  size_t n;
  while ((n = std::fread(buffer, 1, sizeof(buffer), file)) > 0)
    content.append(buffer, n);
  std::fclose(file);
  return content;
}

inline void writeFile(const std::filesystem::path& path, const std::string& content)
{
  std::filesystem::create_directories(path.parent_path());
  FILE* file = std::fopen(path.string().c_str(), "wb");
  if (!file)
    throw std::runtime_error("cannot write " + path.string());
  std::fwrite(content.data(), 1, content.size(), file);
  std::fclose(file);
}

// Test entry functions.
void runSettingsTests();
void runPolicyTests();
void runThemeTests();
void runLibraryTests();

} // namespace shardtest

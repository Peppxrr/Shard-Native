// Runs a real shardcore in a folder of its own and talks to it like the app
// does. Nothing of the user's installation is read or changed.
#pragma once

#include <nlohmann/json.hpp>

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace ix {
class WebSocket;
}

namespace scenario {

struct Failure {
  std::string text;
};
[[noreturn]] void fail(const std::string& text);

// A program that ends together with the test.
class Child {
public:
  Child() = default;
  Child(const std::filesystem::path& exe, const std::wstring& arguments, HANDLE out = nullptr, HANDLE err = nullptr,
        const std::map<std::string, std::string>& environment = {});
  Child(Child&& other) noexcept { *this = std::move(other); }
  Child& operator=(Child&& other) noexcept;
  ~Child() { kill(); }

  bool running() const;
  DWORD pid() const { return pid_; }
  std::optional<DWORD> waitExit(int ms) const;
  void kill();

private:
  HANDLE process_ = nullptr;
  DWORD pid_ = 0;
};

struct Event {
  std::string name;
  nlohmann::json params;
  double at = 0; // seconds since the core started
};

class Core {
public:
  // `config` is the core's config.json, `games` the executables it knows.
  Core(const std::filesystem::path& exe, const nlohmann::json& config, const std::vector<std::string>& games);
  ~Core();

  nlohmann::json call(const std::string& method, const nlohmann::json& params = nlohmann::json::object(), int timeoutMs = 30'000);

  // The next event that matches, starting at `from` (an index from mark()).
  // "" stands for every event.
  size_t mark() const;
  nlohmann::json wait(const std::string& event, int timeoutMs, const std::function<bool(const nlohmann::json&)>& matches = {},
                      size_t from = 0) const;
  std::vector<Event> events(const std::string& name, size_t from = 0) const;

  std::string log() const;
  void waitLog(const std::string& text, int timeoutMs) const;

  // Asks it to stop and returns the exit code.
  DWORD shutdown();
  void kill() { process_.kill(); }
  const std::filesystem::path& folder() const { return folder_; }
  std::vector<std::filesystem::path> files(const std::string& subfolder) const;

private:
  void onMessage(const std::string& text);

  std::filesystem::path folder_;
  Child process_;
  std::unique_ptr<ix::WebSocket> socket_;
  std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();

  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  std::vector<Event> events_;
  std::map<int, nlohmann::json> answers_;
  int nextId_ = 1;
  bool open_ = false;
};

} // namespace scenario

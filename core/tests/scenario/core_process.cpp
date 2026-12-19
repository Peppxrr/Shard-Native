#include "core_process.h"

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include <fstream>
#include <random>
#include <sstream>

namespace scenario {

namespace fs = std::filesystem;
using namespace std::chrono;

void fail(const std::string& text) { throw Failure{text}; }

namespace {

// Every child is in this job, so a crashed test leaves nothing behind.
HANDLE job()
{
  static const HANDLE handle = [] {
    const HANDLE h = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(h, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    return h;
  }();
  return handle;
}

std::wstring environmentBlock(const std::map<std::string, std::string>& extra)
{
  std::wstring block;
  wchar_t* current = GetEnvironmentStringsW();
  for (const wchar_t* at = current; *at; at += wcslen(at) + 1)
    block.append(at, wcslen(at) + 1);
  FreeEnvironmentStringsW(current);
  for (const auto& [name, value] : extra)
    block += fs::path(name + "=" + value).native() + L'\0';
  return block + L'\0';
}

} // namespace

Child::Child(const fs::path& exe, const std::wstring& arguments, HANDLE out, HANDLE err,
             const std::map<std::string, std::string>& environment)
{
  std::wstring command = L"\"" + exe.native() + L"\" " + arguments;
  std::wstring block = environmentBlock(environment);
  STARTUPINFOW startup = {sizeof startup};
  if (out) {
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = out;
    startup.hStdError = err;
  }
  PROCESS_INFORMATION info = {};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, out != nullptr,
                      CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT, block.data(), nullptr, &startup, &info))
    fail("cannot start " + exe.string() + ", error " + std::to_string(GetLastError()));
  AssignProcessToJobObject(job(), info.hProcess);
  ResumeThread(info.hThread);
  CloseHandle(info.hThread);
  process_ = info.hProcess;
  pid_ = info.dwProcessId;
}

Child& Child::operator=(Child&& other) noexcept
{
  std::swap(process_, other.process_);
  std::swap(pid_, other.pid_);
  return *this;
}

bool Child::running() const { return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT; }

std::optional<DWORD> Child::waitExit(int ms) const
{
  if (!process_ || WaitForSingleObject(process_, static_cast<DWORD>(ms)) != WAIT_OBJECT_0)
    return std::nullopt;
  DWORD code = 0;
  GetExitCodeProcess(process_, &code);
  return code;
}

void Child::kill()
{
  if (!process_)
    return;
  TerminateProcess(process_, 1);
  WaitForSingleObject(process_, 5000);
  CloseHandle(process_);
  process_ = nullptr;
}

Core::Core(const fs::path& exe, const nlohmann::json& config, const std::vector<std::string>& games)
{
  std::random_device random;
  folder_ = fs::temp_directory_path() / ("shard-scenario-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(random()));
  fs::create_directories(folder_ / "media");
  nlohmann::json known = {{"version", 10},
                          {"user", nlohmann::json::array()},
                          {"discovered", nlohmann::json::array()},
                          {"customFolders", nlohmann::json::array()},
                          {"ignoredExes", nlohmann::json::array()}};
  for (const std::string& game : games)
    known["user"].push_back({{"id", "u:" + game}, {"name", game}, {"executables", {game}}});
  nlohmann::json settings = config;
  settings["storage"]["clipsDir"] = (folder_ / "media").string();
  std::ofstream(folder_ / "games.json") << known.dump();
  std::ofstream(folder_ / "config.json") << settings.dump();

  SECURITY_ATTRIBUTES inherit = {sizeof inherit, nullptr, TRUE};
  HANDLE read = nullptr, write = nullptr;
  CreatePipe(&read, &write, &inherit, 0);
  SetHandleInformation(read, HANDLE_FLAG_INHERIT, 0);
  const HANDLE logFile = CreateFileW((folder_ / "core.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                     CREATE_ALWAYS, 0, nullptr);
  const std::wstring arguments = L"--config-dir \"" + folder_.native() + L"\" --core-bin \"" + exe.parent_path().native() +
                                 L"\" --games \"" + (folder_ / "games.json").native() + L"\" --port 0 --user-games-only";
  process_ = Child(exe, arguments, write, logFile, {{"SHARD_GAME_CAPTURE_DIAGNOSTICS", "1"}});
  CloseHandle(write);
  CloseHandle(logFile);

  std::string line;
  char c = 0;
  DWORD got = 0;
  while (ReadFile(read, &c, 1, &got, nullptr) && got == 1) {
    if (c != '\n') {
      line += c;
      continue;
    }
    // The process that watches over the core speaks first.
    if (line != "SUPERVISOR READY")
      break;
    line.clear();
  }
  if (line.rfind("PORT ", 0) != 0)
    fail("the core's first line is \"" + line + "\"");
  // The pipe stays open: closing it would make a later write of the core fail.
  ix::initNetSystem();
  socket_ = std::make_unique<ix::WebSocket>();
  socket_->setUrl("ws://127.0.0.1:" + std::to_string(std::stoi(line.substr(5))));
  socket_->disableAutomaticReconnection();
  socket_->setDisabledDefaultHeaders({"Origin"}); // only browsers send one, and the core turns them away
  socket_->setOnMessageCallback([this](const ix::WebSocketMessagePtr& message) {
    if (message->type == ix::WebSocketMessageType::Message) {
      onMessage(message->str);
    } else {
      {
        std::lock_guard lock(mutex_);
        open_ = message->type == ix::WebSocketMessageType::Open || (open_ && message->type != ix::WebSocketMessageType::Close);
      }
      changed_.notify_all();
    }
  });
  socket_->start();
  std::unique_lock lock(mutex_);
  if (!changed_.wait_for(lock, 10s, [this] { return open_; }))
    fail("no connection to the core");
}

Core::~Core()
{
  if (socket_)
    socket_->stop();
  process_.kill();
  if (!std::getenv("SHARD_KEEP_SCENARIO")) {
    std::error_code ec;
    for (int i = 0; i < 20 && fs::exists(folder_, ec); ++i) {
      fs::remove_all(folder_, ec);
      if (ec)
        std::this_thread::sleep_for(100ms);
    }
  }
}

void Core::onMessage(const std::string& text)
{
  const nlohmann::json message = nlohmann::json::parse(text, nullptr, false);
  if (!message.is_object())
    return;
  {
    std::lock_guard lock(mutex_);
    if (message.contains("id") && message["id"].is_number_integer())
      answers_[message["id"].get<int>()] = message;
    else if (message.contains("method"))
      events_.push_back({message["method"], message.value("params", nlohmann::json::object()),
                         duration<double>(steady_clock::now() - started_).count()});
  }
  changed_.notify_all();
}

nlohmann::json Core::call(const std::string& method, const nlohmann::json& params, int timeoutMs)
{
  int id = 0;
  {
    std::lock_guard lock(mutex_);
    id = nextId_++;
  }
  if (!open_)
    fail("the connection to the core is gone before " + method);
  socket_->send(nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump());
  std::unique_lock lock(mutex_);
  if (!changed_.wait_for(lock, milliseconds(timeoutMs), [&] { return answers_.count(id) != 0; }))
    fail("no answer to " + method);
  const nlohmann::json answer = answers_[id];
  if (answer.contains("error"))
    fail(method + ": " + answer["error"].dump());
  return answer.value("result", nlohmann::json());
}

size_t Core::mark() const
{
  std::lock_guard lock(mutex_);
  return events_.size();
}

nlohmann::json Core::wait(const std::string& event, int timeoutMs, const std::function<bool(const nlohmann::json&)>& matches,
                          size_t from) const
{
  std::unique_lock lock(mutex_);
  nlohmann::json found;
  size_t next = from;
  const bool ok = changed_.wait_for(lock, milliseconds(timeoutMs), [&] {
    for (; next < events_.size(); ++next)
      if ((event.empty() || events_[next].name == event) && (!matches || matches(events_[next].params))) {
        found = events_[next].params;
        return true;
      }
    return false;
  });
  if (!ok) {
    std::string latest;
    for (const Event& e : events_)
      if (e.name == event)
        latest = "; the last one was " + e.params.dump();
    fail("no matching \"" + event + "\" event within " + std::to_string(timeoutMs / 1000) + " s" + latest);
  }
  return found;
}

std::vector<Event> Core::events(const std::string& name, size_t from) const
{
  std::lock_guard lock(mutex_);
  std::vector<Event> out;
  for (size_t i = from; i < events_.size(); ++i)
    if (events_[i].name == name)
      out.push_back(events_[i]);
  return out;
}

std::string Core::log() const
{
  std::ifstream in(folder_ / "core.log", std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

void Core::waitLog(const std::string& text, int timeoutMs) const
{
  const auto deadline = steady_clock::now() + milliseconds(timeoutMs);
  while (log().find(text) == std::string::npos) {
    if (steady_clock::now() > deadline)
      fail("the core never logged \"" + text + "\"");
    std::this_thread::sleep_for(100ms);
  }
}

DWORD Core::shutdown()
{
  call("shutdown");
  const auto code = process_.waitExit(20'000);
  if (!code)
    fail("the core did not stop within 20 s");
  return *code;
}

std::vector<fs::path> Core::files(const std::string& subfolder) const
{
  std::vector<fs::path> out;
  std::error_code ec;
  for (const auto& entry : fs::recursive_directory_iterator(folder_ / "media", ec))
    if (entry.is_regular_file() && (subfolder.empty() || entry.path().parent_path().filename() == subfolder))
      out.push_back(entry.path());
  std::sort(out.begin(), out.end());
  return out;
}

} // namespace scenario

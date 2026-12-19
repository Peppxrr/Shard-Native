// Server side of OBS Studio 32.2.1 shared/ipc-util/pipe-windows.c (ISC license,
// Copyright (C) Lain Bailey), without its reader thread.
#include "capture/windows/hook/hook_pipe.h"

#include "capture/windows/hook/hook_protocol.h"

#include <array>

namespace shard::hook {

struct HookPipe::State {
  UniqueHandle pipe;
  UniqueHandle event; // manual reset
  OVERLAPPED overlapped = {};
  bool connected = false;
  bool pending = false;
  std::array<char, 4096> buffer;

  void startRead()
  {
    overlapped = {};
    overlapped.hEvent = event.get();
    // Completion is always reported through the event, also when the read
    // finishes immediately.
    pending = ReadFile(pipe.get(), buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &overlapped) ||
              GetLastError() == ERROR_IO_PENDING || GetLastError() == ERROR_MORE_DATA;
  }
};

HookPipe::HookPipe() = default;
HookPipe::~HookPipe() { close(); }

bool HookPipe::open(uint32_t pid)
{
  close();
  auto state = std::make_unique<State>();
  state->event = UniqueHandle(CreateEventW(nullptr, TRUE, FALSE, nullptr));
  if (!state->event)
    return false;

  // Null DACL: the game may run as another user or at a lower integrity level.
  SECURITY_DESCRIPTOR descriptor;
  InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION);
  SetSecurityDescriptorDacl(&descriptor, TRUE, nullptr, FALSE);
  SECURITY_ATTRIBUTES security = {sizeof(security), &descriptor, FALSE};
  // One instance: this is also what keeps two capture apps off one hook.
  state->pipe = UniqueHandle(CreateNamedPipeW(
      pipePath(pid).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
      PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 64 * 1024, 64 * 1024, 0,
      &security));
  if (!state->pipe)
    return false;

  state->overlapped.hEvent = state->event.get();
  if (ConnectNamedPipe(state->pipe.get(), &state->overlapped) || GetLastError() == ERROR_PIPE_CONNECTED) {
    state->connected = true;
    state->startRead();
  } else if (GetLastError() == ERROR_IO_PENDING) {
    state->pending = true;
  } else {
    return false;
  }
  state_ = std::move(state);
  return true;
}

void HookPipe::close()
{
  if (!state_)
    return;
  if (state_->pending) {
    // The kernel writes to the OVERLAPPED and buffer until the cancellation
    // has completed.
    DWORD bytes = 0;
    CancelIoEx(state_->pipe.get(), &state_->overlapped);
    GetOverlappedResult(state_->pipe.get(), &state_->overlapped, &bytes, TRUE);
  }
  state_.reset();
}

HANDLE HookPipe::event() const { return state_ && state_->pending ? state_->event.get() : nullptr; }

bool HookPipe::read(std::string& message)
{
  if (!state_ || !state_->pending)
    return false;
  DWORD bytes = 0;
  if (!GetOverlappedResult(state_->pipe.get(), &state_->overlapped, &bytes, FALSE)) {
    if (GetLastError() != ERROR_IO_INCOMPLETE)
      state_->pending = false; // the game closed its end
    return false;
  }
  if (!state_->connected) {
    state_->connected = true;
    state_->startRead();
    return false;
  }
  message.assign(state_->buffer.data(), bytes);
  while (!message.empty() && (message.back() == '\0' || message.back() == '\n'))
    message.pop_back();
  state_->startRead();
  return true;
}

std::string hookApiFromLogLine(std::string_view line)
{
  constexpr std::string_view kSuffix = " capture successful";
  if (line.size() <= kSuffix.size() || line.substr(line.size() - kSuffix.size()) != kSuffix)
    return {};
  const std::string_view api = line.substr(0, line.find(' '));
  if (api == "gl")
    return "opengl";
  for (const std::string_view known : {"d3d8", "d3d9", "d3d10", "d3d11", "d3d12", "vulkan"})
    if (api == known)
      return std::string(known);
  return {};
}

} // namespace shard::hook

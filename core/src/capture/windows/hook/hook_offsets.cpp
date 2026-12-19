// Behaviour of OBS Studio 32.2.1 plugins/win-capture/load-graphics-offsets.c
// (GPL-2.0-or-later, Copyright (C) Lain Bailey and the OBS Studio contributors).
#include "capture/windows/hook/hook_offsets.h"

#include "capture/windows/hook/hook_handle.h"
#include "capture/windows/hook/hook_payload.h"
#include "capture/windows/hook/hook_process.h"
#include "hook_offsets_pins.h" // generated
#include "log.h"

#include <chrono>
#include <cstdlib>
#include <map>
#include <memory>
#include <sstream>

namespace shard::hook {

namespace {

namespace fs = std::filesystem;

bool runHelper(const fs::path& helper, std::string& output, std::string& error)
{
  HANDLE rawRead = nullptr, rawWrite = nullptr;
  // The output is far smaller than the pipe's buffer, so it can be read after
  // the helper has exited.
  if (!CreatePipe(&rawRead, &rawWrite, nullptr, 64 * 1024)) {
    error = "CreatePipe failed (" + std::to_string(GetLastError()) + ")";
    return false;
  }
  const UniqueHandle read(rawRead);
  UniqueHandle write(rawWrite);
  const UniqueHandle process = startHelperProgram(helper, {}, {}, write.get(), error);
  write.reset();
  if (!process)
    return false;
  // A wedged display driver can hang device creation.
  if (WaitForSingleObject(process.get(), 15000) != WAIT_OBJECT_0) {
    TerminateProcess(process.get(), 1);
    error = "timed out";
    return false;
  }
  char buffer[1024];
  DWORD length = 0;
  while (ReadFile(read.get(), buffer, sizeof(buffer), &length, nullptr) && length)
    output.append(buffer, length);
  DWORD exitCode = 0;
  GetExitCodeProcess(process.get(), &exitCode);
  if (exitCode != 0 || output.empty()) {
    error = "exit code " + std::to_string(static_cast<long>(exitCode)) + (output.empty() ? ", no output" : "");
    return false;
  }
  return true;
}

bool hasDirect3D9(const GraphicsOffsets& offsets)
{
  return offsets.d3d9.present && offsets.d3d9.presentEx && offsets.d3d9.presentSwap;
}

bool hasDxgi(const GraphicsOffsets& offsets) { return offsets.dxgi.present && offsets.dxgi.resize; }

} // namespace

std::optional<GraphicsOffsets> parseGraphicsOffsets(const std::string& text)
{
  GraphicsOffsets offsets = {};
  struct Key {
    const char* section;
    const char* name;
    uint32_t* value;
  };
  const Key keys[] = {
      {"d3d8", "present", &offsets.d3d8.present},
      {"d3d9", "present", &offsets.d3d9.present},
      {"d3d9", "present_ex", &offsets.d3d9.presentEx},
      {"d3d9", "present_swap", &offsets.d3d9.presentSwap},
      {"d3d9", "d3d9_clsoff", &offsets.d3d9.d3d9ClassOffset},
      {"d3d9", "is_d3d9ex_clsoff", &offsets.d3d9.isD3d9exClassOffset},
      {"dxgi", "present", &offsets.dxgi.present},
      {"dxgi", "present1", &offsets.dxgi.present1},
      {"dxgi", "resize", &offsets.dxgi.resize},
      {"dxgi", "release", &offsets.dxgi2.release},
  };
  bool any = false;
  std::string section, line;
  std::istringstream lines(text);
  while (std::getline(lines, line)) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
      line.pop_back();
    if (line.size() > 2 && line.front() == '[' && line.back() == ']') {
      section = line.substr(1, line.size() - 2);
      continue;
    }
    const size_t equals = line.find('=');
    if (equals == std::string::npos)
      continue;
    const std::string name = line.substr(0, equals);
    for (const Key& key : keys) {
      if (section == key.section && name == key.name) {
        *key.value = static_cast<uint32_t>(std::strtoul(line.c_str() + equals + 1, nullptr, 0));
        any = true;
      }
    }
  }
  return any ? std::optional(offsets) : std::nullopt;
}

bool offsetsComplete(const GraphicsOffsets& offsets) { return hasDirect3D9(offsets) && hasDxgi(offsets); }

std::optional<GraphicsOffsets> measureGraphicsOffsets(const fs::path& helper, const std::string& sha256,
                                                      std::string& error)
{
  if (sha256.empty()) {
    error = "this build has no such helper";
    return std::nullopt;
  }
  // Held until the helper has exited.
  const UniqueHandle file = openPinnedFile(helper, sha256, error);
  if (!file)
    return std::nullopt;
  std::string output;
  if (!runHelper(helper, output, error))
    return std::nullopt;
  auto offsets = parseGraphicsOffsets(output);
  if (!offsets)
    error = "unrecognised output";
  else if (!hasDirect3D9(*offsets) && !hasDxgi(*offsets)) {
    error = "no Direct3D device could be created";
    offsets.reset();
  }
  return offsets;
}

std::string offsetsHelperSha256(bool is64Bit) { return is64Bit ? kOffsetsHelper64Sha256 : kOffsetsHelper32Sha256; }

OffsetsStatus MeasuredOffsets::get(int64_t nowMs)
{
  using State = OffsetsStatus::State;
  std::lock_guard<std::mutex> lock(mutex_);
  if (offsets_)
    return {State::Ready, *offsets_};

  if (!running_.valid() && retry_.due(nowMs))
    running_ = std::async(std::launch::async, [measure = measure_] {
      Result result;
      result.offsets = measure(result.error);
      return result;
    });
  if (!running_.valid())
    return {};
  if (running_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
    return {State::Measuring, {}};

  const Result result = running_.get();
  const bool complete = result.offsets && offsetsComplete(*result.offsets);
  if (!complete)
    retry_.failed(nowMs);
  // Windows without Direct3D 9 or DXGI may exist, but a device that could not
  // be created this time is far more likely. So measure a few times before
  // settling for half.
  if (complete || (result.offsets && retry_.failures() >= 3)) {
    offsets_ = result.offsets;
    return {State::Ready, *offsets_};
  }
  if (retry_.failures() == 1)
    logFormat("[game-capture] %s graphics offsets unavailable, %s games are not hooked for now: %s", name_.c_str(),
              name_.c_str(), result.offsets ? "incomplete measurement" : result.error.c_str());
  return {};
}

OffsetsStatus graphicsOffsets(const fs::path& payloadDirectory, bool is64Bit, int64_t nowMs)
{
  static std::mutex mutex;
  static std::map<std::wstring, std::unique_ptr<MeasuredOffsets>> byHelper;
  const fs::path helper = payloadDirectory / (is64Bit ? "get-graphics-offsets64.exe" : "get-graphics-offsets32.exe");
  MeasuredOffsets* measured = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex);
    auto& entry = byHelper[helper.native()];
    if (!entry)
      entry = std::make_unique<MeasuredOffsets>(is64Bit ? "64-bit" : "32-bit", [helper, is64Bit](std::string& error) {
        return measureGraphicsOffsets(helper, offsetsHelperSha256(is64Bit), error);
      });
    measured = entry.get();
  }
  return measured->get(nowMs);
}

} // namespace shard::hook

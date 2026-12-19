// Game Capture client without a game: protocol names, payload verification,
// attach policy, format mapping, cursor shapes, Vulkan registration.
//
//   shard_hook_tests <payload directory>
#include "capture/windows/cursor_capture.h"
#include "capture/windows/hook/hook_injector.h"
#include "capture/windows/hook/hook_objects.h"
#include "capture/windows/hook/hook_offsets.h"
#include "capture/windows/hook/hook_payload.h"
#include "capture/windows/hook/hook_pipe.h"
#include "capture/windows/hook/hook_policy.h"
#include "capture/windows/hook/hook_protocol.h"
#include "capture/windows/hook/hook_surface.h"
#include "capture/windows/hook/hook_window.h"
#include "capture/windows/hook/vulkan_layer.h"
#include "capture/hook_source.h"
#include "log.h"
#include "test_device.h"

#include "../../../shared/tests/test_util.h"

#include <atomic>
#include <fstream>

using namespace shard;
using namespace shard::hook;
namespace fs = std::filesystem;

namespace {

void testProtocolNames()
{
  CHECK(objectName(kEventRestart, 1234) == L"CaptureHook_Restart1234");
  CHECK(objectName(kMapHookInfo, 7) == L"CaptureHook_HookInfo7");
  CHECK(pipePath(1234) == L"\\\\.\\pipe\\CaptureHook_Pipe1234");
  CHECK(textureMapName(0x10A2C, 3) == L"CaptureHook_Texture_68140_3");

  CHECK_EQ(captureIntervalNs(60, 1), uint64_t{8'333'333});
  CHECK_EQ(captureIntervalNs(60000, 1001), uint64_t{8'341'666});
  CHECK_EQ(captureIntervalNs(0, 1), uint64_t{0});

  CHECK_EQ(hookApiFromLogLine("d3d11 shared texture capture successful"), std::string("d3d11"));
  CHECK_EQ(hookApiFromLogLine("gl memory capture successful"), std::string("opengl"));
  CHECK_EQ(hookApiFromLogLine("vulkan shared texture capture successful"), std::string("vulkan"));
  CHECK_EQ(hookApiFromLogLine("Hooked DXGI"), std::string());
  CHECK_EQ(hookApiFromLogLine("nonsense capture successful"), std::string());
  CHECK_EQ(hookApiFromLogLine(""), std::string());
}

void testNamedObjects()
{
  // A stand-in for the hook in this process.
  const uint32_t pid = GetCurrentProcessId();
  const TargetObjects objects(GetCurrentProcess(), pid);
  CHECK(!objects.appContainer());
  CHECK(!objects.openEvent(kEventRestart));
  CHECK_EQ(GetLastError(), DWORD{ERROR_FILE_NOT_FOUND});
  {
    const UniqueHandle event(CreateEventW(nullptr, FALSE, FALSE, objectName(kEventRestart, pid).c_str()));
    const UniqueHandle opened = objects.openEvent(kEventRestart);
    CHECK(opened && SetEvent(opened.get()));
    CHECK(signalled(event.get()));
    CHECK(!signalled(event.get())); // auto-reset
  }
  const UniqueHandle keepalive = objects.createMutex(kMutexKeepalive);
  CHECK(keepalive && objects.openMutex(kMutexKeepalive));

  const UniqueHandle map(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(HookInfo),
                                            objectName(kMapHookInfo, pid).c_str()));
  const UniqueHandle openedMap = objects.openInfoMap();
  CHECK(static_cast<bool>(openedMap));
  const MappedView view(openedMap.get());
  CHECK(view && view.size() >= sizeof(HookInfo));
  CHECK(!objects.openTextureMap(1, 1));
}

void testPipe()
{
  const uint32_t pid = GetCurrentProcessId();
  HookPipe pipe;
  CHECK(pipe.event() == nullptr);
  CHECK(pipe.open(pid));
  HookPipe second;
  CHECK(!second.open(pid)); // only one capture app per process

  const UniqueHandle client(
      CreateFileW(pipePath(pid).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
  CHECK(static_cast<bool>(client));
  DWORD mode = PIPE_READMODE_MESSAGE, written = 0;
  SetNamedPipeHandleState(client.get(), &mode, nullptr, nullptr);
  for (const char* line : {"first", "second"})
    CHECK(WriteFile(client.get(), line, static_cast<DWORD>(strlen(line) + 1), &written, nullptr));

  std::vector<std::string> lines;
  for (int i = 0; i < 20 && lines.size() < 2 && pipe.event(); ++i) {
    WaitForSingleObject(pipe.event(), 100);
    std::string line;
    while (pipe.read(line))
      lines.push_back(line);
  }
  CHECK_EQ(lines.size(), size_t{2});
  CHECK(lines.size() == 2 && lines[0] == "first" && lines[1] == "second");
  pipe.close();
  CHECK(second.open(pid));
}

void testSchedule()
{
  const HookTiming timing;
  AttachSchedule schedule;
  CHECK(!schedule.due(0));
  CHECK_EQ(schedule.nextMs(), AttachSchedule::kNever);

  // A window that is already there is hooked at once.
  schedule.requestNow(1000);
  CHECK(schedule.due(1000));
  CHECK(schedule.windowFound(1000, false));
  schedule.attachFailed(1000);
  CHECK(!schedule.due(1000 + timing.retryMs - 1));
  CHECK(schedule.due(1000 + timing.retryMs));

  // One that appears while waiting gets time to start.
  schedule.noWindow(5000);
  CHECK_EQ(schedule.nextMs(), 5000 + timing.retryMs);
  CHECK(!schedule.windowFound(7000, false));
  CHECK_EQ(schedule.nextMs(), 7000 + timing.targetStartupMs);
  CHECK(schedule.windowFound(10000, false));
  // Unless the hook is in it already.
  schedule.noWindow(20000);
  CHECK(schedule.windowFound(22000, true));

  schedule.captureFailed(30000);
  CHECK_EQ(schedule.nextMs(), 30000 + timing.errorRetryMs);
  schedule.notBefore(36000);
  CHECK_EQ(schedule.nextMs(), int64_t{36000});
  schedule.notBefore(31000);
  CHECK_EQ(schedule.nextMs(), int64_t{36000});

  schedule.latchError();
  CHECK(schedule.latched() && !schedule.due(1'000'000));
  schedule.attachFailed(40000);
  CHECK(!schedule.due(1'000'000));
  schedule.requestNow(50000);
  CHECK(schedule.due(50000));
  schedule.stop();
  CHECK(!schedule.due(1'000'000));
}

void testHelperGate()
{
  const HookTiming timing;
  HelperGate gate;
  CHECK(!gate.blocked(10, 0));
  gate.launched(10, 1000);
  CHECK(gate.running() && gate.blocked(10, 1000));
  // One helper at a time, also for another target.
  CHECK(gate.blocked(11, 1000));
  gate.exited();
  CHECK(!gate.blocked(11, 2000));
  // The same target waits for the initialization timeout.
  CHECK(gate.blocked(10, 1000 + timing.initTimeoutMs - 1));
  CHECK(!gate.blocked(10, 1000 + timing.initTimeoutMs));

  // A hook that was launched for this target must capture in time...
  CHECK(!gate.timedOut(10, 2000, 2000 + timing.initTimeoutMs - 1));
  CHECK(gate.timedOut(10, 2000, 2000 + timing.initTimeoutMs));
  // ...one that was there before may wait for a minimized game.
  CHECK(!gate.timedOut(11, 2000, 1'000'000));
  gate.captured();
  CHECK(!gate.timedOut(10, 2000, 1'000'000));
  CHECK(!gate.blocked(10, 2000));
  CHECK(!gate.launchedFor(0));
}

void testWindowRules()
{
  CHECK(hookBlockedExe("explorer.exe"));
  CHECK(hookBlockedExe("Chrome.EXE"));
  CHECK(!hookBlockedExe("game.exe"));
  CHECK(!hookBlockedExe(""));
  CHECK(sameFileName("game.exe", "Game.EXE"));
  CHECK(sameFileName("spiel-\xC3\xA4.exe", "Spiel-\xC3\x84.exe")); // a umlaut, small and capital
  CHECK(!sameFileName("game.exe", "game2.exe"));
  CHECK(!sameFileName("", "game.exe"));
  wchar_t self[MAX_PATH];
  GetModuleFileNameW(nullptr, self, MAX_PATH);
  CHECK(sameFileName(processExeName(GetCurrentProcess()), fs::path(self).filename().string()));
  CHECK_EQ(windowRating(true, false), 0);
  CHECK(windowRating(false, true) < windowRating(false, false));

  CHECK(!findTargetWindow(CaptureSubject{}));
  CaptureSubject nobody;
  nobody.kind = CaptureSubject::Kind::Window;
  nobody.exe = "shard_no_such_program.exe";
  CHECK(!findTargetWindow(nobody));
  // Never this process, whatever was asked for.
  CaptureSubject own = nobody;
  own.pid = GetCurrentProcessId();
  CHECK(!findTargetWindow(own));
  CHECK(!windowBelongsTo(nullptr, 0));

  CHECK(!threadSuspended(GetCurrentProcessId(), GetCurrentThreadId()));
  wchar_t program[MAX_PATH];
  GetModuleFileNameW(nullptr, program, MAX_PATH);
  STARTUPINFOW startup = {sizeof(startup)};
  PROCESS_INFORMATION process = {};
  CHECK(CreateProcessW(program, nullptr, nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr,
                       &startup, &process));
  // Its thread enters the suspended state when the scheduler first runs it.
  bool suspended = false;
  for (int i = 0; i < 1000 && !suspended; ++i) {
    suspended = threadSuspended(process.dwProcessId, process.dwThreadId);
    if (!suspended)
      Sleep(10);
  }
  CHECK(suspended);
  TerminateProcess(process.hProcess, 0);
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
}

void testOffsets(const fs::path& directory)
{
  const auto parsed = parseGraphicsOffsets("[d3d8]\r\npresent=0x10\r\n[d3d9]\npresent=0x20\npresent_ex=0x21\n"
                                           "present_swap=0x22\nd3d9_clsoff=0x23\nis_d3d9ex_clsoff=0x24\n"
                                           "[dxgi]\npresent=0x30\npresent1=0x31\nresize=0x32\nrelease=0x33\n");
  CHECK(parsed.has_value());
  if (parsed) {
    CHECK_EQ(parsed->d3d8.present, 0x10u);
    CHECK_EQ(parsed->d3d9.present, 0x20u);
    CHECK_EQ(parsed->d3d9.presentEx, 0x21u);
    CHECK_EQ(parsed->d3d9.presentSwap, 0x22u);
    CHECK_EQ(parsed->d3d9.d3d9ClassOffset, 0x23u);
    CHECK_EQ(parsed->d3d9.isD3d9exClassOffset, 0x24u);
    CHECK_EQ(parsed->dxgi.present, 0x30u);
    CHECK_EQ(parsed->dxgi.present1, 0x31u);
    CHECK_EQ(parsed->dxgi.resize, 0x32u);
    CHECK_EQ(parsed->dxgi2.release, 0x33u);
    CHECK_EQ(parsed->d3d12.executeCommandLists, 0u);
  }
  CHECK(!parseGraphicsOffsets(""));
  CHECK(!parseGraphicsOffsets("failed to register\n"));

  GraphicsOffsets complete = {};
  CHECK(!offsetsComplete(complete));
  complete.d3d9 = {1, 2, 3, 0, 0};
  CHECK(!offsetsComplete(complete));
  complete.dxgi = {1, 2, 0};
  CHECK(offsetsComplete(complete));

  // Only the programs of this build are started.
  for (const bool is64Bit : {true, false}) {
    const std::string sha256 = offsetsHelperSha256(is64Bit);
    if (!is64Bit && sha256.empty())
      continue; // a Debug build without the x86 compiler
    const char* name = is64Bit ? "get-graphics-offsets64.exe" : "get-graphics-offsets32.exe";
    std::string error;
    CHECK(static_cast<bool>(openPinnedFile(directory / name, sha256, error)));
    CHECK_EQ(error, std::string());
  }
  shardtest::TempDir temp("shard-hook-offsets-");
  const fs::path changed = temp.path / "get-graphics-offsets64.exe";
  fs::copy_file(directory / "get-graphics-offsets64.exe", changed);
  std::ofstream(changed, std::ios::binary | std::ios::app).put('x');
  std::string error;
  CHECK(!measureGraphicsOffsets(changed, offsetsHelperSha256(true), error));
  CHECK(error.find("SHA-256") == 0);
  CHECK(!measureGraphicsOffsets(temp.path / "missing.exe", offsetsHelperSha256(true), error));
  CHECK(error.find("file not found") == 0);
  CHECK(!measureGraphicsOffsets(changed, "", error));
}

// The result of a measurement that has been started.
OffsetsStatus finished(MeasuredOffsets& measured, int64_t nowMs)
{
  OffsetsStatus status = measured.get(nowMs);
  for (int i = 0; i < 5000 && status.state == OffsetsStatus::State::Measuring; ++i) {
    Sleep(2);
    status = measured.get(nowMs);
  }
  return status;
}

void testRepeatedMeasurement()
{
  using State = OffsetsStatus::State;
  GraphicsOffsets complete = {}, half = {};
  complete.d3d9 = {1, 2, 3, 0, 0};
  complete.dxgi = half.dxgi = {4, 5, 6};

  std::atomic<int> runs = 0;
  std::atomic<bool> works = false;
  MeasuredOffsets recovering("test", [&](std::string&) {
    ++runs;
    return works ? std::optional(complete) : std::nullopt;
  });
  CHECK(finished(recovering, 0).state == State::Unavailable);
  // Asking again does not measure again, until the delay is over.
  for (int64_t now = 0; now < 10'000; now += 500)
    CHECK(recovering.get(now).state == State::Unavailable);
  CHECK_EQ(runs.load(), 1);
  CHECK(finished(recovering, 10'000).state == State::Unavailable);
  CHECK_EQ(runs.load(), 2);
  CHECK(recovering.get(69'000).state == State::Unavailable); // the next one takes longer
  CHECK_EQ(runs.load(), 2);
  works = true;
  const OffsetsStatus recovered = finished(recovering, 70'000);
  CHECK(recovered.state == State::Ready && recovered.offsets.dxgi.present == 4);
  CHECK(recovering.get(1'000'000'000).state == State::Ready);
  CHECK_EQ(runs.load(), 3); // kept for good

  // Half a result is used only when it stays that way.
  MeasuredOffsets partial("test", [&](std::string&) { return std::optional(half); });
  CHECK(finished(partial, 0).state == State::Unavailable);
  CHECK(finished(partial, 10'000).state == State::Unavailable);
  CHECK(finished(partial, 70'000).state == State::Ready);

  OffsetsRetry retry;
  CHECK(retry.due(0));
  int64_t now = 0;
  for (int i = 0; i < 10; ++i) {
    retry.failed(now);
    now += 600'000;
    CHECK(!retry.due(now - 600'000) && retry.due(now)); // at most every ten minutes in the end
  }
}

void testSharedMemoryFallback()
{
  SharedMemoryFallback fallback;
  const ProcessKey game{10, 1000}, other{11, 1000}, reusedPid{10, 2000};
  CHECK(!fallback.active(game) && !fallback.active({}) && !fallback.gaveUp(game));
  CHECK(fallback.textureFailed(game));
  CHECK(fallback.active(game) && !fallback.gaveUp(game));
  CHECK(!fallback.active(other) && !fallback.active(reusedPid));
  CHECK(!fallback.textureFailed(game)); // once per process
  CHECK(fallback.gaveUp(game) && !fallback.gaveUp(reusedPid));
  fallback.tryAgain();
  CHECK(fallback.active(game) && !fallback.gaveUp(game)); // still not with textures
  CHECK(!fallback.textureFailed(game) && fallback.gaveUp(game));
  CHECK(fallback.textureFailed(reusedPid) && !fallback.active(game));
}

void testMappedView()
{
  // A section whose pages the other side has only reserved.
  constexpr DWORD kSize = 64 * 1024;
  const UniqueHandle reserved(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | SEC_RESERVE, 0, kSize, nullptr));
  const MappedView view(reserved.get());
  CHECK(view.data() != nullptr);
  CHECK_EQ(view.size(), size_t{0});
  CHECK(VirtualAlloc(view.data(), 4096, MEM_COMMIT, PAGE_READWRITE) != nullptr);
  CHECK_EQ(MappedView(reserved.get()).size(), size_t{4096}); // the committed part

  const UniqueHandle committed(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, kSize, nullptr));
  CHECK_EQ(MappedView(committed.get()).size(), size_t{kSize});
}

// Stands for the game's window in object names. Differs per process, so that
// two runs at the same time do not share memory.
HWND surfaceWindow() { return reinterpret_cast<HWND>(uintptr_t{0x10000000} + GetCurrentProcessId()); }

HookSurface::OpenResult openResult(const HookInfo& info, std::string& error)
{
  const TargetObjects objects(GetCurrentProcess(), GetCurrentProcessId());
  std::shared_ptr<HookSurface> surface;
  return HookSurface::open(objects, info, surfaceWindow(), nullptr, surface, error);
}

void testSurfaces()
{
  // The client never hands out an _SRGB view: the bytes stay sRGB-encoded.
  CHECK_EQ(surfaceViewFormat(DXGI_FORMAT_R8G8B8A8_TYPELESS), DXGI_FORMAT_R8G8B8A8_UNORM);
  CHECK_EQ(surfaceViewFormat(DXGI_FORMAT_B8G8R8A8_TYPELESS), DXGI_FORMAT_B8G8R8A8_UNORM);
  CHECK_EQ(surfaceViewFormat(DXGI_FORMAT_B8G8R8X8_TYPELESS), DXGI_FORMAT_B8G8R8X8_UNORM);
  CHECK_EQ(surfaceViewFormat(DXGI_FORMAT_R10G10B10A2_UNORM), DXGI_FORMAT_R10G10B10A2_UNORM);
  CHECK_EQ(surfaceViewFormat(DXGI_FORMAT_R16G16B16A16_FLOAT), DXGI_FORMAT_R16G16B16A16_FLOAT);
  CHECK_EQ(surfaceViewFormat(DXGI_FORMAT_D32_FLOAT), DXGI_FORMAT_UNKNOWN);

  CHECK(surfaceColorSpace(DXGI_FORMAT_R16G16B16A16_FLOAT, false) == gpu::ColorSpace::Scrgb);
  CHECK(surfaceColorSpace(DXGI_FORMAT_R16G16B16A16_FLOAT, true) == gpu::ColorSpace::Scrgb);
  CHECK(surfaceColorSpace(DXGI_FORMAT_R10G10B10A2_UNORM, true) == gpu::ColorSpace::Hdr10Pq);
  CHECK(surfaceColorSpace(DXGI_FORMAT_R10G10B10A2_UNORM, false) == gpu::ColorSpace::Srgb);
  CHECK(surfaceColorSpace(DXGI_FORMAT_B8G8R8A8_UNORM, true) == gpu::ColorSpace::Srgb);

  // 16-bit images: 11 pixels use both the vector and the scalar path, with a
  // source pitch that is larger than the row.
  constexpr uint32_t kWidth = 11, kHeight = 2, kPitch = 32;
  const auto expand = [&](DXGI_FORMAT format, uint16_t pixel) {
    std::vector<uint8_t> source(kPitch * kHeight, 0xEE), target(kWidth * kHeight * 4);
    for (uint32_t y = 0; y < kHeight; ++y)
      for (uint32_t x = 0; x < kWidth; ++x)
        memcpy(&source[kPitch * y + x * 2], &pixel, 2);
    expand16BitImage(format, source.data(), kPitch, target.data(), kWidth * 4, kWidth, kHeight);
    uint32_t first = 0;
    memcpy(&first, target.data(), 4);
    for (uint32_t i = 0; i < kWidth * kHeight; ++i) {
      uint32_t value = 0;
      memcpy(&value, &target[i * 4], 4);
      if (value != first)
        return uint32_t{0xDEADBEEF}; // the two paths disagree
    }
    return first;
  };
  CHECK_EQ(expand(DXGI_FORMAT_B5G6R5_UNORM, 0x0000), 0xFF030103u);
  CHECK_EQ(expand(DXGI_FORMAT_B5G6R5_UNORM, 0xFFFF), 0xFFFBFDFBu);
  CHECK_EQ(expand(DXGI_FORMAT_B5G6R5_UNORM, 0xF800), 0xFFFB0103u); // red
  CHECK_EQ(expand(DXGI_FORMAT_B5G6R5_UNORM, 0x07E0), 0xFF03FD03u); // green
  CHECK_EQ(expand(DXGI_FORMAT_B5G6R5_UNORM, 0x001F), 0xFF0301FBu); // blue
  CHECK_EQ(expand(DXGI_FORMAT_B5G5R5A1_UNORM, 0xFFFF), 0xFFFBFBFBu);
  CHECK_EQ(expand(DXGI_FORMAT_B5G5R5A1_UNORM, 0x7C00), 0x00FB0303u); // red, alpha 0
  CHECK_EQ(expand(DXGI_FORMAT_B5G5R5A1_UNORM, 0x83E0), 0xFF03FB03u); // green, alpha 1

  // What a game can write into the shared memory is not trusted.
  HookInfo info = {};
  std::string error;
  CHECK(openResult(info, error) == HookSurface::OpenResult::Failed);
  info.cx = info.cy = 100000;
  CHECK(openResult(info, error) == HookSurface::OpenResult::Failed);
  info.cx = info.cy = 64;
  info.mapId = 9;
  CHECK(openResult(info, error) == HookSurface::OpenResult::Retry); // no such mapping (yet)

  const uint32_t pid = GetCurrentProcessId();
  const UniqueHandle mutex1(CreateMutexW(nullptr, FALSE, objectName(kMutexTexture1, pid).c_str()));
  const UniqueHandle mutex2(CreateMutexW(nullptr, FALSE, objectName(kMutexTexture2, pid).c_str()));
  const std::wstring mapName = textureMapName(reinterpret_cast<uintptr_t>(surfaceWindow()), 9);
  const UniqueHandle map(
      CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 64 * 1024, mapName.c_str()));
  const MappedView view(map.get());
  auto* header = static_cast<SharedMemoryHeader*>(view.data());
  info.type = CaptureType::Memory;
  info.format = DXGI_FORMAT_B8G8R8A8_UNORM;
  info.pitch = 64 * 4;
  *header = {-1, 32, 60 * 1024}; // the second image ends behind the mapping
  CHECK(openResult(info, error) == HookSurface::OpenResult::Failed);
  CHECK_EQ(error, std::string("inconsistent shared-memory layout"));
  *header = {-1, 32, 32 + 64 * 64 * 4};
  info.pitch = 64; // shorter than a row
  CHECK(openResult(info, error) == HookSurface::OpenResult::Failed);

  // The same memory read through a real device.
  test::TestDevice device(D3D_DRIVER_TYPE_WARP);
  if (!device.valid())
    return;
  info.pitch = 64 * 4;
  std::shared_ptr<HookSurface> surface;
  const TargetObjects objects(GetCurrentProcess(), pid);
  CHECK(HookSurface::open(objects, info, surfaceWindow(), device.device(), surface, error) ==
        HookSurface::OpenResult::Ok);
  if (!surface)
    return;
  CHECK(surface->sharedMemory() && surface->width() == 64 && surface->viewFormat() == DXGI_FORMAT_B8G8R8A8_UNORM);
  CHECK(!surface->update(device.context()) && !surface->hasContent()); // nothing captured yet
  header->lastTexture = 1;
  CHECK(surface->update(device.context()) && surface->hasContent());
  header->lastTexture = 77;
  CHECK(!surface->update(device.context()));
}

void testPayload(const fs::path& payload)
{
  CHECK_EQ(pinnedManifest().obsVersion, std::string("32.2.1"));
  CHECK_EQ(pinnedManifest().files.size(), size_t{4});

  std::string error;
  auto opened = HookPayload::open(payload, error);
  CHECK_EQ(error, std::string());
  CHECK(opened != nullptr);

  CHECK(!parsePayloadManifest("", error));
  CHECK(!parsePayloadManifest("{\"obsVersion\":\"1\"}", error));

  const PayloadFile dll = *pinnedManifest().find("graphics-hook64.dll");
  const std::string& signer = pinnedManifest().signer;
  FileCheck check = FileCheck::Rejected;
  CHECK(static_cast<bool>(openPayloadFile(payload / dll.name, dll, signer, error, &check)));
  CHECK(check == FileCheck::Ok);
  PayloadFile wrongSigner = dll;
  wrongSigner.signerThumbprint.replace(0, 4, "0000");
  CHECK(!openPayloadFile(payload / dll.name, wrongSigner, signer, error, &check));
  CHECK(check == FileCheck::Rejected);
  CHECK(!openPayloadFile(payload / dll.name, dll, "Somebody else", error));
  PayloadFile wrongArchitecture = dll;
  wrongArchitecture.name = "graphics-hook32.dll";
  CHECK(!openPayloadFile(payload / dll.name, wrongArchitecture, signer, error));
  CHECK_EQ(error, std::string("wrong processor architecture"));

  const auto copyPayload = [&](const fs::path& target) {
    fs::create_directories(target);
    for (const auto& entry : fs::directory_iterator(payload))
      if (entry.is_regular_file())
        fs::copy_file(entry.path(), target / entry.path().filename(), fs::copy_options::overwrite_existing);
  };
  shardtest::TempDir temp("shard-hook-payload-");

  copyPayload(temp.path);
  auto copy = HookPayload::open(temp.path, error);
  CHECK(copy != nullptr);
  if (copy) {
    // While a file is held it can be loaded and started, but not changed.
    const fs::path file = copy->hookDll(true);
    UniqueHandle held = copy->openVerified(file, error, &check);
    CHECK(held && check == FileCheck::Ok);
    CHECK(!UniqueHandle(CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, 0, nullptr)));
    CHECK_EQ(GetLastError(), DWORD{ERROR_SHARING_VIOLATION});
    CHECK(!DeleteFileW(file.c_str()));
    CHECK(!MoveFileW(file.c_str(), (temp.path / "moved.dll").c_str()));
    CHECK(!MoveFileW(temp.path.c_str(), (temp.path.native() + L"-moved").c_str()));
    CHECK(static_cast<bool>(copy->openVerified(file, error))); // a second capture source
    // Maps the DLL the way LoadLibrary does, without running it.
    const HMODULE image = LoadLibraryExW(file.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
    CHECK(image != nullptr);
    if (image)
      FreeLibrary(image);
    held.reset();

    // Somebody else is writing it: not a reason to give up for good.
    {
      const UniqueHandle writer(CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
      CHECK(!copy->openVerified(file, error, &check));
      CHECK(check == FileCheck::Unreadable);
    }

    // Changed after it was verified, with the same size and write time.
    WIN32_FILE_ATTRIBUTE_DATA before = {}, after = {};
    GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &before);
    {
      const UniqueHandle writer(CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
      DWORD written = 0;
      SetFilePointer(writer.get(), 0x1000, nullptr, FILE_BEGIN);
      CHECK(WriteFile(writer.get(), "x", 1, &written, nullptr));
      CHECK(SetFileTime(writer.get(), &before.ftCreationTime, &before.ftLastAccessTime, &before.ftLastWriteTime));
    }
    GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &after);
    CHECK(CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) == 0 && before.nFileSizeLow == after.nFileSizeLow);
    CHECK(!copy->openVerified(file, error, &check));
    CHECK(check == FileCheck::Rejected);
    CHECK(error.find("SHA-256") != std::string::npos);
    CHECK(static_cast<bool>(copy->openVerified(copy->hookDll(false), error)));
    CHECK(!copy->openVerified(temp.path / "shard-vulkan64.json", error)); // not a pinned file
    // And nothing is launched from it.
    HelperLaunch launch;
    launch.pid = GetCurrentProcessId();
    launch.threadId = 0;
    bool rejected = false;
    CHECK(!launchInjectHelper(*copy, launch, error, rejected));
    CHECK(rejected);
  }
  CHECK(!HookPayload::open(temp.path, error));
  test::TestDevice device(D3D_DRIVER_TYPE_WARP);
  if (device.valid())
    CHECK(!HookSource::create(device, temp.path.string()));

  copyPayload(temp.path);
  CHECK(HookPayload::open(temp.path, error) != nullptr);
  // One changed digit in the installed manifest.
  std::string manifest = shardtest::readFile(temp.path / "manifest.json");
  const std::string hash = dll.sha256;
  std::string other = hash;
  other[0] = other[0] == '0' ? '1' : '0';
  manifest.replace(manifest.find(hash), hash.size(), other);
  shardtest::writeFile(temp.path / "manifest.json", manifest);
  CHECK(!HookPayload::open(temp.path, error));
  CHECK(error.find("manifest.json does not match") != std::string::npos);

  copyPayload(temp.path);
  fs::remove(temp.path / "inject-helper32.exe");
  CHECK(!HookPayload::open(temp.path, error));
  CHECK(error.find("inject-helper32.exe") != std::string::npos);
  CHECK(!HookPayload::open(temp.path / "nothing", error));
}

void testVulkanRegistration(const fs::path& payload)
{
  // A private key instead of the one the Vulkan loader reads.
  const std::wstring keyName = L"Software\\ShardHookTest-" + std::to_wstring(GetCurrentProcessId());
  HKEY root = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, keyName.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &root,
                      nullptr) != ERROR_SUCCESS) {
    CHECK(false);
    return;
  }
  shardtest::TempDir temp("shard-hook-vulkan-");
  shardtest::writeFile(temp.path / "shard-vulkan64.json", "{}");
  const std::wstring existing = (temp.path / "shard-vulkan64.json").wstring();
  const std::wstring stale = (temp.path / "gone" / "shard-vulkan64.json").wstring();
  const std::wstring foreign = (temp.path / "gone" / "obs-vulkan64.json").wstring();
  HKEY layers = nullptr;
  RegCreateKeyExW(root, L"SOFTWARE\\Khronos\\Vulkan\\ImplicitLayers", 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS,
                  nullptr, &layers, nullptr);
  const DWORD zero = 0;
  for (const std::wstring* name : {&existing, &stale, &foreign})
    RegSetValueExW(layers, name->c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
  const auto has = [&](const std::wstring& name) {
    return RegQueryValueExW(layers, name.c_str(), nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
  };

  std::string error;
  CHECK(!vulkanLayerRegistered(payload, root));
  CHECK(registerVulkanLayer(payload, error, root));
  CHECK(vulkanLayerRegistered(payload, root));
  CHECK(has(existing) && has(foreign) && !has(stale));
  CHECK(registerVulkanLayer(payload, error, root)); // again is fine
  unregisterVulkanLayer(payload, root);
  CHECK(!vulkanLayerRegistered(payload, root));
  CHECK(has(existing) && has(foreign));

  // A payload that is refused loses the registration it had, and nobody else
  // does. First a directory without a payload, then one without a manifest.
  CHECK(registerVulkanLayer(payload, error, root));
  CHECK(!registerVulkanLayer(temp.path, error, root));
  CHECK(!has(existing) && has(foreign) && vulkanLayerRegistered(payload, root));
  for (const auto& entry : fs::directory_iterator(payload))
    fs::copy_file(entry.path(), temp.path / entry.path().filename(), fs::copy_options::overwrite_existing);
  CHECK(registerVulkanLayer(temp.path, error, root) && has(existing));
  fs::remove(temp.path / "shard-vulkan32.json");
  CHECK(!registerVulkanLayer(temp.path, error, root));
  CHECK(!has(existing) && has(foreign) && vulkanLayerRegistered(payload, root));

  RegCloseKey(layers);
  RegDeleteTreeW(root, nullptr);
  RegCloseKey(root);
  RegDeleteKeyW(HKEY_CURRENT_USER, keyName.c_str());
}

void testCursor()
{
  // 8x1: black, white, transparent, inverted, then four transparent pixels.
  const uint8_t mask[] = {0b00111111, 0x00, 0b01010000, 0x00};
  const auto pixels = cursorPixelsFromMask(mask, 2, 8, 1);
  uint32_t values[8];
  CHECK_EQ(pixels.size(), sizeof(values));
  memcpy(values, pixels.data(), sizeof(values));
  CHECK_EQ(values[0], 0xFF000000u);
  CHECK_EQ(values[1], 0x00FFFFFFu);
  CHECK_EQ(values[2], 0x00000000u);
  CHECK_EQ(values[3], 0xFFFFFFFFu);
  CHECK_EQ(values[7], 0x00000000u);

  const CursorImage arrow = readCursorImage(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512))); // IDC_ARROW
  CHECK(arrow.valid());
  CHECK_EQ(arrow.pixels.size(), size_t{arrow.width} * arrow.height * 4);
  bool opaque = false, transparent = false;
  for (size_t i = 3; i < arrow.pixels.size(); i += 4)
    (arrow.pixels[i] ? opaque : transparent) = true;
  CHECK(opaque && transparent);

  // A monochrome cursor of our own: 32x32, transparent except an inverting bar.
  std::vector<uint8_t> andBits(32 * 4, 0xFF), xorBits(32 * 4, 0);
  for (int y = 0; y < 32; ++y)
    xorBits[static_cast<size_t>(y) * 4] = 0x80;
  const HCURSOR beam = CreateCursor(nullptr, 5, 6, 32, 32, andBits.data(), xorBits.data());
  const CursorImage image = readCursorImage(beam);
  DestroyCursor(beam);
  CHECK(image.valid() && image.width == 32 && image.height == 32);
  CHECK_EQ(image.hotspotX, 5);
  CHECK_EQ(image.hotspotY, 6);
  CHECK(image.monochrome);
  if (image.valid()) {
    uint32_t first = 0, second = 0;
    memcpy(&first, image.pixels.data(), 4);
    memcpy(&second, image.pixels.data() + 4, 4);
    CHECK_EQ(first, 0xFFFFFFFFu);
    CHECK_EQ(second, 0u);
  }
  CHECK(!readCursorImage(nullptr).valid());
}

void testHelperErrors()
{
  CHECK(injectHelperError(5).find("access denied") == 0);
  CHECK_EQ(injectHelperError(static_cast<uint32_t>(-3)), std::string("cannot open the target process"));
  CHECK_EQ(injectHelperError(1400), std::string("error 1400"));
}

} // namespace

int main(int argc, char** argv)
{
  // Started suspended by testWindowRules(); never gets here in that role.
  if (argc < 2)
    return 2;
  const fs::path payload = fs::absolute(argv[1]);
  logStart();
  testProtocolNames();
  testNamedObjects();
  testPipe();
  testSchedule();
  testHelperGate();
  testWindowRules();
  testOffsets(payload);
  testRepeatedMeasurement();
  testSharedMemoryFallback();
  testMappedView();
  testSurfaces();
  testPayload(payload);
  testVulkanRegistration(payload);
  testCursor();
  testHelperErrors();
  logStop();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

// The control side of the Game Capture client against a stand-in for the hook.
//
//   shard_hook_protocol_tests <payload directory>
//
// The stand-in is a second instance of this program that creates the hook's
// named objects itself and answers like the DLL would. Because it "already has
// the hook", the client never starts an inject helper: nothing is injected, no
// graphics API is hooked, and the client renders on the software adapter. The
// stand-in's window is off screen.
#include "capture/windows/hook/hook_protocol.h"
#include "capture/windows/hook/hook_source_windows.h"
#include "test_device.h"

#include "../../../shared/tests/test_util.h"

#include <atomic>
#include <cstring>
#include <functional>

using namespace shard;
using namespace shard::hook;
namespace fs = std::filesystem;

namespace {

constexpr wchar_t kWindowClass[] = L"ShardHookStandIn";
constexpr uint32_t kSize = 64;
constexpr uint32_t kPixel = 0xFF204060;

// ---------------------------------------------------------------- stand-in --

// What the stand-in counts, in the part of HookInfo the hook does not use.
enum Counter { kInits, kTextures, kMemories };

struct StandIn {
  const uint32_t pid = GetCurrentProcessId();
  HWND window = nullptr;
  HookInfo* info = nullptr;
  UniqueHandle ready;
  UniqueHandle map;
  uint32_t mapId = 0;

  void publish(bool memory)
  {
    map.reset();
    const DWORD size = memory ? 32 + 2 * kSize * kSize * 4 : sizeof(SharedTextureHeader);
    map = UniqueHandle(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, size,
                                          textureMapName(reinterpret_cast<uintptr_t>(window), ++mapId).c_str()));
    const MappedView view(map.get());
    if (memory) {
      auto* header = static_cast<SharedMemoryHeader*>(view.data());
      *header = {0, 32, 32 + kSize * kSize * 4};
      auto* pixels = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(view.data()) + 32);
      for (uint32_t i = 0; i < 2 * kSize * kSize; ++i)
        pixels[i] = kPixel;
    } else {
      // No device can open this, like a texture of another GPU.
      static_cast<SharedTextureHeader*>(view.data())->textureHandle = 0x12345678;
    }
    info->versionMajor = kHookVersionMajor;
    info->versionMinor = kHookVersionMinor;
    info->type = memory ? CaptureType::Memory : CaptureType::Texture;
    info->window = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(window));
    info->format = DXGI_FORMAT_B8G8R8A8_UNORM;
    info->cx = info->cy = kSize;
    info->pitch = kSize * 4;
    info->mapId = mapId;
    ++info->reserved[memory ? kMemories : kTextures];
    SetEvent(ready.get());
  }
};

// Modes: shareable  answers a request for shared memory with it, otherwise
//                   with a texture nobody can open
//        texture    always with such a texture, like the D3D12 hook
//        flood      as shareable, and writes to the log pipe without pause
//        reserved   its settings are in memory that is not there
int runStandIn(const std::wstring& mode)
{
  StandIn hook;
  const auto name = [&](const wchar_t* base) { return objectName(base, hook.pid); };
  const UniqueHandle stop(CreateEventW(nullptr, FALSE, FALSE, name(kEventStop).c_str()));
  const UniqueHandle init(CreateEventW(nullptr, FALSE, FALSE, name(kEventInit).c_str()));
  hook.ready = UniqueHandle(CreateEventW(nullptr, FALSE, FALSE, name(kEventReady).c_str()));
  const UniqueHandle mutex1(CreateMutexW(nullptr, FALSE, name(kMutexTexture1).c_str()));
  const UniqueHandle mutex2(CreateMutexW(nullptr, FALSE, name(kMutexTexture2).c_str()));
  const DWORD commit = mode == L"reserved" ? SEC_RESERVE : SEC_COMMIT;
  const UniqueHandle infoMap(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE | commit, 0,
                                                sizeof(HookInfo), name(kMapHookInfo).c_str()));
  const MappedView infoView(infoMap.get());
  hook.info = static_cast<HookInfo*>(infoView.data());
  const UniqueHandle restart(CreateEventW(nullptr, FALSE, FALSE, name(kEventRestart).c_str()));

  WNDCLASSW windowClass = {};
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpfnWndProc = DefWindowProcW;
  windowClass.lpszClassName = kWindowClass;
  RegisterClassW(&windowClass);
  hook.window = CreateWindowExW(WS_EX_NOACTIVATE, kWindowClass, (L"stand-in " + std::to_wstring(hook.pid)).c_str(),
                                WS_POPUP, -32000, -32000, kSize, kSize, nullptr, nullptr, windowClass.hInstance, nullptr);
  ShowWindow(hook.window, SW_SHOWNOACTIVATE);

  UniqueHandle pipe;
  const ULONGLONG endMs = GetTickCount64() + 30'000;
  while (GetTickCount64() < endMs) {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
      DispatchMessageW(&message);
    if (signalled(init.get()))
      ++hook.info->reserved[kInits];
    if (signalled(stop.get()))
      hook.map.reset();
    if (signalled(restart.get()) && mode != L"reserved")
      hook.publish(mode != L"texture" && hook.info->forceShmem);
    if (mode == L"flood") {
      if (!pipe)
        pipe = UniqueHandle(CreateFileW(pipePath(hook.pid).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                        OPEN_EXISTING, 0, nullptr));
      DWORD written = 0;
      for (int i = 0; pipe && i < 1000; ++i)
        if (!WriteFile(pipe.get(), "noise", 6, &written, nullptr))
          pipe.reset();
    }
    if (!pipe)
      Sleep(2);
  }
  return 0;
}

// ------------------------------------------------------------------ client --

class Target {
public:
  Target(const wchar_t* mode, HANDLE job)
  {
    wchar_t program[MAX_PATH];
    GetModuleFileNameW(nullptr, program, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(program) + L"\" --stand-in " + mode;
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION info = {};
    if (!CreateProcessW(program, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                        nullptr, &startup, &info))
      return;
    AssignProcessToJobObject(job, info.hProcess);
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);
    process_ = UniqueHandle(info.hProcess);
    pid_ = info.dwProcessId;
    const std::wstring title = L"stand-in " + std::to_wstring(pid_);
    for (int i = 0; i < 500 && !ready_; ++i) {
      Sleep(10);
      const HWND window = FindWindowW(kWindowClass, title.c_str());
      ready_ = window && IsWindowVisible(window);
    }
    infoMap_ = UniqueHandle(OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, objectName(kMapHookInfo, pid_).c_str()));
    info_ = MappedView(infoMap_.get());
  }
  ~Target()
  {
    if (process_)
      TerminateProcess(process_.get(), 0);
  }

  bool ready() const { return ready_ && info_; }
  bool running() const { return WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT; }
  uint32_t pid() const { return pid_; }
  uint32_t count(Counter counter) const { return static_cast<const volatile HookInfo*>(info_.data())->reserved[counter]; }
  // A client holds the keepalive mutex exactly while it is attached.
  bool clientAttached() const
  {
    return static_cast<bool>(UniqueHandle(OpenMutexW(SYNCHRONIZE, FALSE, objectName(kMutexKeepalive, pid_).c_str())));
  }

  CaptureSubject subject(const char* exe = "Shard_Hook_Protocol_Tests.exe") const
  {
    CaptureSubject subject;
    subject.kind = CaptureSubject::Kind::Window;
    subject.exe = exe;
    subject.title = "stand-in " + std::to_string(pid_);
    subject.pid = pid_;
    return subject;
  }

private:
  UniqueHandle process_;
  UniqueHandle infoMap_;
  MappedView info_;
  uint32_t pid_ = 0;
  bool ready_ = false;
};

struct Environment {
  test::TestDevice device{D3D_DRIVER_TYPE_WARP};
  std::shared_ptr<HookPayload> payload;
  UniqueHandle job;
  // What the next measurement says.
  std::atomic<OffsetsStatus::State> offsets = OffsetsStatus::State::Ready;

  std::unique_ptr<WindowsHookSource> source()
  {
    HookOptions options;
    options.timing.retryMs = options.timing.errorRetryMs = options.timing.helperPollMs = 30;
    options.offsets = [this](bool) { return OffsetsStatus{offsets, {}}; };
    return std::make_unique<WindowsHookSource>(device, payload, options);
  }
};

bool waitFor(const std::function<bool()>& condition, int timeoutMs = 3000)
{
  const ULONGLONG endMs = GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
  while (GetTickCount64() < endMs) {
    if (condition())
      return true;
    Sleep(5);
  }
  return condition();
}

// A pid that now belongs to another program.
void testOtherProcess(Environment& environment)
{
  Target target(L"shareable", environment.job.get());
  CHECK(target.ready());
  const auto source = environment.source();
  source->setTarget(target.subject("the_game.exe"));
  CHECK(waitFor([&] { return source->unavailableReason(target.pid()) == "hook_other_process"; }));
  Sleep(200); // several more attempts
  CHECK(!target.clientAttached());
  CHECK_EQ(target.count(kInits), 0u);
  CHECK(!source->size().valid());
  CHECK_EQ(source->helperLaunches(), 0u);
  // The same process under its own name is fine.
  source->setTarget(target.subject());
  CHECK(waitFor([&] { return target.count(kInits) > 0; }));
}

// Without offsets the hook must not be initialized.
void testMissingOffsets(Environment& environment)
{
  Target target(L"shareable", environment.job.get());
  CHECK(target.ready());
  environment.offsets = OffsetsStatus::State::Unavailable;
  const auto source = environment.source();
  source->setTarget(target.subject());
  CHECK(waitFor([&] { return source->unavailableReason(target.pid()) == "hook_offsets_unavailable"; }));
  Sleep(200);
  environment.offsets = OffsetsStatus::State::Measuring;
  Sleep(200);
  CHECK(!target.clientAttached());
  CHECK_EQ(target.count(kInits), 0u);
  CHECK_EQ(source->helperLaunches(), 0u);

  environment.offsets = OffsetsStatus::State::Ready;
  CHECK(waitFor([&] { return target.count(kInits) > 0; }));
  CHECK_EQ(source->unavailableReason(target.pid()), std::string());
}

// A texture of another GPU: once more with shared memory, and that stays.
void testSharedMemoryInstead(Environment& environment)
{
  Target target(L"shareable", environment.job.get());
  CHECK(target.ready());
  const auto source = environment.source();
  source->setTarget(target.subject());
  SourceFrame frame;
  CHECK(waitFor([&] {
    source->renderTick(0);
    return source->acquire(frame);
  }));
  CHECK_EQ(source->facts().mode, std::string("shared_memory"));
  CHECK(frame.width == kSize && frame.height == kSize && frame.texture);
  CHECK_EQ(target.count(kTextures), 1u);
  CHECK_EQ(target.count(kMemories), 1u);
  source->retry(); // does not ask for a texture again
  CHECK(waitFor([&] { return target.count(kMemories) == 2; }));
  CHECK_EQ(target.count(kTextures), 1u);
  CHECK_EQ(source->helperLaunches(), 0u);
}

// The same for an API whose hook has no shared memory: stop after the second
// attempt instead of attaching for the whole session.
void testNoSharedMemory(Environment& environment)
{
  Target target(L"texture", environment.job.get());
  CHECK(target.ready());
  const auto source = environment.source();
  source->setTarget(target.subject());
  CHECK(waitFor([&] { return source->unavailableReason(target.pid()) == "hook_other_gpu"; }));
  Sleep(300);
  CHECK_EQ(target.count(kTextures), 2u);
  CHECK(!target.clientAttached());
  CHECK(!source->size().valid());
  // The core sends the target again whenever the game's title changes.
  CaptureSubject renamed = target.subject();
  for (int i = 0; i < 4; ++i) {
    renamed.title += "!";
    source->setTarget(renamed);
    Sleep(60);
  }
  CHECK_EQ(target.count(kTextures), 2u);
  CHECK_EQ(source->unavailableReason(target.pid()), std::string("hook_other_gpu"));
  source->retry();
  CHECK(waitFor([&] { return target.count(kTextures) == 3; }));
  Sleep(200);
  CHECK_EQ(target.count(kTextures), 3u);
}

// The session has no game any more, or records the desktop instead: the game
// is let go and stays alone.
void testNotAWindow(Environment& environment)
{
  Target target(L"shareable", environment.job.get());
  CHECK(target.ready());
  const auto source = environment.source();
  for (const auto kind : {CaptureSubject::Kind::None, CaptureSubject::Kind::Monitor}) {
    source->setTarget(target.subject());
    SourceFrame frame;
    CHECK(waitFor([&] {
      source->renderTick(0);
      return source->acquire(frame);
    }));
    CHECK(target.clientAttached());
    CaptureSubject other = target.subject(); // even when it still names the game
    other.kind = kind;
    source->setTarget(other);
    CHECK(waitFor([&] { return !target.clientAttached(); }));
    const uint32_t inits = target.count(kInits);
    source->retry();
    Sleep(200);
    source->renderTick(0);
    CHECK(!target.clientAttached() && !source->size().valid() && !source->acquire(frame));
    CHECK_EQ(target.count(kInits), inits);
  }
}

// A process that fills the log pipe must not keep the control thread busy.
void testPipeFlood(Environment& environment)
{
  Target target(L"flood", environment.job.get());
  CHECK(target.ready());
  auto source = environment.source();
  source->setTarget(target.subject());
  SourceFrame frame;
  CHECK(waitFor([&] {
    source->renderTick(0);
    return source->acquire(frame);
  }));
  CHECK(target.clientAttached());
  const ULONGLONG startMs = GetTickCount64();
  source->setTarget(CaptureSubject{});
  CHECK(waitFor([&] { return !target.clientAttached(); }, 1000));
  source->setTarget(target.subject());
  CHECK(waitFor([&] { return target.clientAttached(); }, 1000));
  source.reset();
  CHECK(GetTickCount64() - startMs < 2500);
  CHECK(!target.clientAttached());
}

void testReservedMemory(Environment& environment)
{
  Target target(L"reserved", environment.job.get());
  CHECK(target.ready());
  const auto source = environment.source();
  source->setTarget(target.subject());
  Sleep(300);
  CHECK(!source->size().valid());
  CHECK(target.running());
  CHECK_EQ(source->helperLaunches(), 0u);
}

} // namespace

int main(int argc, char** argv)
{
  if (argc == 3 && std::strcmp(argv[1], "--stand-in") == 0)
    return runStandIn(std::wstring(argv[2], argv[2] + std::strlen(argv[2])));
  if (argc != 2)
    return 2;
  Environment environment;
  if (!environment.device.valid()) {
    std::printf("no software Direct3D 11 device\n");
    return 77;
  }
  std::string error;
  environment.payload = HookPayload::open(fs::absolute(argv[1]), error);
  if (!environment.payload) {
    std::printf("payload: %s\n", error.c_str());
    return 1;
  }
  environment.job = UniqueHandle(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(environment.job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));

  testOtherProcess(environment);
  testMissingOffsets(environment);
  testSharedMemoryInstead(environment);
  testNoSharedMemory(environment);
  testReservedMemory(environment);
  testNotAWindow(environment);
  testPipeFlood(environment);
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

// Hooks a real process with the signed payload and compares what comes out.
//
//   shard_hook_live_test <payload dir> <fixture.exe> <api> [option...]
//
// Options: memory       expect shared-memory capture
//          force-memory ask the hook for shared memory
//          scrgb, pq    expected colour space (pq also sets the display to HDR)
//          lifecycle    also resize, detach, re-attach, restart and exit
//          minimized    start with a minimized window
//          fixture:<x>  pass <x> to the fixture
//
// Only processes started here are ever hooked. Exit code 77 = skipped.
#include "capture/windows/hook/hook_source_windows.h"
#include "log.h"
#include "media/clock.h"
#include "test_device.h"

#include "fixtures/fixture.h"

#include "../../../shared/tests/test_util.h"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

using namespace shard;
using namespace shard::hook;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

namespace {

struct Options {
  fs::path payload, fixture;
  std::string api;
  bool memory = false, forceMemory = false, lifecycle = false, minimized = false;
  gpu::ColorSpace space = gpu::ColorSpace::Srgb;
  std::vector<std::wstring> fixtureFlags;
};

int64_t elapsedMs(int64_t sinceUs) { return (mediaNowUs() - sinceUs) / 1000; }

// A fixture process. It cannot outlive the test: the job kills it.
class Fixture {
public:
  Fixture(const Options& options, HANDLE job)
  {
    static int count = 0;
    title_ = L"Shard hook fixture " + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++count);
    std::wstring command = L"\"" + options.fixture.native() + L"\" \"" + title_ + L"\" 320 180";
    for (const auto& flag : options.fixtureFlags)
      command += L" " + flag;
    STARTUPINFOW startup = {sizeof(startup)};
    PROCESS_INFORMATION info = {};
    if (!CreateProcessW(options.fixture.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &startup, &info))
      return;
    AssignProcessToJobObject(job, info.hProcess);
    ResumeThread(info.hThread);
    CloseHandle(info.hThread);
    process_ = UniqueHandle(info.hProcess);
    pid_ = info.dwProcessId;
    for (int i = 0; i < 1000 && running() && !window_; ++i) {
      Sleep(10);
      const HWND window = FindWindowW(L"ShardHookFixture", title_.c_str());
      if (window && IsWindowVisible(window))
        window_ = window;
    }
  }
  ~Fixture()
  {
    if (process_ && running()) {
      PostMessageW(window_, WM_CLOSE, 0, 0);
      if (WaitForSingleObject(process_.get(), 2000) != WAIT_OBJECT_0)
        TerminateProcess(process_.get(), 1);
    }
  }

  bool running() const { return process_ && WaitForSingleObject(process_.get(), 0) == WAIT_TIMEOUT; }
  bool ready() const { return window_ != nullptr; }
  DWORD exitCode() const
  {
    DWORD code = 0;
    GetExitCodeProcess(process_.get(), &code);
    return code;
  }
  HWND window() const { return window_; }
  uint32_t pid() const { return pid_; }
  void post(UINT message, WPARAM wparam = 0, LPARAM lparam = 0) const { PostMessageW(window_, message, wparam, lparam); }
  void kill() { TerminateProcess(process_.get(), 0); }

  CaptureSubject subject(const Options& options) const
  {
    CaptureSubject subject;
    subject.kind = CaptureSubject::Kind::Window;
    subject.exe = options.fixture.filename().string();
    for (char& c : subject.exe)
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const wchar_t c : title_)
      subject.title += static_cast<char>(c);
    subject.cls = "ShardHookFixture";
    subject.pid = pid_;
    return subject;
  }

private:
  std::wstring title_;
  UniqueHandle process_;
  uint32_t pid_ = 0;
  HWND window_ = nullptr;
};

struct Pixel {
  float r = 0, g = 0, b = 0;
};

// Reads one pixel per quadrant, in the texture's own encoding.
bool readQuadrants(test::TestDevice& device, const SourceFrame& frame, Pixel (&pixels)[4])
{
  auto* view = static_cast<ID3D11ShaderResourceView*>(frame.texture.handle);
  ComPtr<ID3D11Resource> resource;
  view->GetResource(&resource);
  ComPtr<ID3D11Texture2D> texture;
  if (FAILED(resource.As(&texture)))
    return false;
  D3D11_TEXTURE2D_DESC desc = {};
  texture->GetDesc(&desc);
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc = {};
  view->GetDesc(&viewDesc);
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = desc.MiscFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ComPtr<ID3D11Texture2D> staging;
  if (FAILED(device.device()->CreateTexture2D(&desc, nullptr, &staging)))
    return false;
  device.context()->CopyResource(staging.Get(), texture.Get());
  D3D11_MAPPED_SUBRESOURCE map = {};
  if (FAILED(device.context()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
    return false;
  for (int quadrant = 0; quadrant < 4; ++quadrant) {
    const uint32_t x = frame.width * (quadrant % 2 ? 3 : 1) / 4;
    uint32_t y = frame.height * (quadrant / 2 ? 3 : 1) / 4;
    if (frame.flipY)
      y = frame.height - 1 - y;
    const uint8_t* row = static_cast<const uint8_t*>(map.pData) + size_t{map.RowPitch} * y;
    Pixel& pixel = pixels[quadrant];
    switch (viewDesc.Format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM: pixel = {row[x * 4] / 255.f, row[x * 4 + 1] / 255.f, row[x * 4 + 2] / 255.f}; break;
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM: pixel = {row[x * 4 + 2] / 255.f, row[x * 4 + 1] / 255.f, row[x * 4] / 255.f}; break;
    case DXGI_FORMAT_R10G10B10A2_UNORM: {
      uint32_t value;
      memcpy(&value, row + x * 4, 4);
      pixel = {(value & 1023) / 1023.f, (value >> 10 & 1023) / 1023.f, (value >> 20 & 1023) / 1023.f};
      break;
    }
    case DXGI_FORMAT_R16G16B16A16_FLOAT: {
      DirectX::PackedVector::HALF value[4];
      memcpy(value, row + size_t{x} * 8, 8);
      pixel = {DirectX::PackedVector::XMConvertHalfToFloat(value[0]), DirectX::PackedVector::XMConvertHalfToFloat(value[1]),
               DirectX::PackedVector::XMConvertHalfToFloat(value[2])};
      break;
    }
    default: std::fprintf(stderr, "unexpected view format %d\n", viewDesc.Format); pixel = {-1, -1, -1};
    }
  }
  device.context()->Unmap(staging.Get(), 0);
  return true;
}

class Capture {
public:
  Capture(test::TestDevice& device, std::shared_ptr<HookPayload> payload, const Options& options)
      : device_(device)
  {
    HookOptions hookOptions;
    hookOptions.forceSharedMemory = options.forceMemory;
    source_ = std::make_unique<WindowsHookSource>(device, std::move(payload), hookOptions);
    source_->setDisplayHdr(options.space == gpu::ColorSpace::Hdr10Pq);
  }

  WindowsHookSource& source() { return *source_; }

  // One output frame. The slowest tick is recorded: none may wait.
  bool tick()
  {
    const int64_t start = mediaNowUs();
    source_->renderTick(start);
    const bool acquired = source_->acquire(frame_);
    slowestTickUs_ = std::max(slowestTickUs_, mediaNowUs() - start);
    device_.context()->Flush();
    return acquired;
  }

  bool waitFor(const std::function<bool()>& condition, int timeoutMs)
  {
    const int64_t start = mediaNowUs();
    while (elapsedMs(start) < timeoutMs) {
      if (condition())
        return true;
      Sleep(8);
    }
    return false;
  }

  // Waits until the image has this size and the colours of this phase.
  bool waitForPattern(uint32_t width, uint32_t height, int phase, int timeoutMs = 15000)
  {
    const int64_t start = mediaNowUs();
    const bool ok = waitFor(
        [&] { return tick() && frame_.width == width && frame_.height == height && matches(phase); }, timeoutMs);
    if (ok) {
      std::printf("  %ux%u phase %d after %lld ms\n", width, height, phase, static_cast<long long>(elapsedMs(start)));
    } else {
      std::printf("  no match within %d ms; last frame %ux%u\n", timeoutMs, frame_.width, frame_.height);
      for (const Pixel& pixel : pixels_)
        std::printf("    %.3f %.3f %.3f\n", pixel.r * 255, pixel.g * 255, pixel.b * 255);
    }
    return ok;
  }

  bool waitForNothing(int timeoutMs)
  {
    return waitFor([&] { return !tick() && !source_->size().valid(); }, timeoutMs);
  }

  const SourceFrame& frame() const { return frame_; }
  int64_t slowestTickUs() const { return slowestTickUs_; }

private:
  bool matches(int phase)
  {
    if (!readQuadrants(device_, frame_, pixels_))
      return false;
    constexpr float tolerance = 2.f / 255.f;
    for (int quadrant = 0; quadrant < 4; ++quadrant) {
      const fixture::Color color = fixture::quadrantColor(quadrant, phase);
      if (std::fabs(pixels_[quadrant].r - color.r / 255.f) > tolerance ||
          std::fabs(pixels_[quadrant].g - color.g / 255.f) > tolerance ||
          std::fabs(pixels_[quadrant].b - color.b / 255.f) > tolerance)
        return false;
    }
    return true;
  }

  test::TestDevice& device_;
  std::unique_ptr<WindowsHookSource> source_;
  SourceFrame frame_;
  Pixel pixels_[4];
  int64_t slowestTickUs_ = 0;
};

void checkFacts(Capture& capture, const Options& options, HWND window)
{
  const HookFacts facts = capture.source().facts();
  CHECK_EQ(facts.mode, std::string(options.memory || options.forceMemory ? "shared_memory" : "shared_texture"));
  // The hook's log line can arrive a moment after the first image.
  CHECK(capture.waitFor([&] { return capture.source().facts().api == options.api; }, 1000));
  CHECK_EQ(capture.source().facts().api, options.api);
  CHECK(capture.frame().colorSpace == options.space);
  CHECK_EQ(capture.source().hookedWindow().value_or(0), reinterpret_cast<uintptr_t>(window));
  CHECK(!capture.frame().cursor.texture); // the fixture is never in the foreground
}

void runLifecycle(Capture& capture, Fixture& first, const Options& options, HANDLE job)
{
  WindowsHookSource& source = capture.source();

  std::printf("live content\n");
  first.post(fixture::kPhase, 1);
  CHECK(capture.waitForPattern(320, 180, 1));
  const uint64_t serial = capture.frame().serial;
  CHECK(capture.waitFor([&] { return capture.tick() && capture.frame().serial != serial; }, 1000));

  std::printf("resize\n");
  first.post(fixture::kResize, 500, 300);
  CHECK(capture.waitForPattern(500, 300, 1));
  CHECK(source.size().width == 500 && source.size().height == 300);
  CHECK_EQ(source.helperLaunches(), 1u);

  std::printf("minimized\n");
  ShowWindow(first.window(), SW_SHOWMINNOACTIVE);
  first.post(fixture::kPhase, 2);
  Sleep(700); // more than one liveness check
  CHECK(capture.tick() && source.size().valid()); // the hook stays attached
  ShowWindow(first.window(), SW_SHOWNOACTIVATE);
  CHECK(capture.waitForPattern(500, 300, 2));
  CHECK_EQ(source.helperLaunches(), 1u);

  std::printf("same target again\n");
  source.setTarget(first.subject(options));
  CaptureSubject renamed = first.subject(options);
  renamed.title = "Another title";
  source.setTarget(renamed);
  for (int i = 0; i < 20; ++i, Sleep(8))
    CHECK(capture.tick()); // no interruption

  std::printf("retry restarts the hook in place\n");
  {
    // The gap can be shorter than the time between two looks. Then the picture
    // comes from a new surface. Holding the old one keeps its address in use.
    const ComPtr<ID3D11ShaderResourceView> before(static_cast<ID3D11ShaderResourceView*>(capture.frame().texture.handle));
    source.retry();
    CHECK(capture.waitFor(
        [&] { return capture.tick() ? capture.frame().texture.handle != before.Get() : !source.size().valid(); }, 2000));
  }
  CHECK(capture.waitForPattern(500, 300, 2));
  CHECK_EQ(source.helperLaunches(), 1u);

  std::printf("detach\n");
  source.setTarget(CaptureSubject{});
  CHECK(!source.size().valid());
  CHECK(!source.hookedWindow());
  CHECK(!capture.tick());
  Sleep(300);
  CHECK(first.running());

  std::printf("re-attach without injecting\n");
  first.post(fixture::kPhase, 3);
  source.setTarget(first.subject(options));
  CHECK(capture.waitForPattern(500, 300, 3));
  CHECK_EQ(source.helperLaunches(), 1u);

  std::printf("GPU objects released and reopened\n");
  source.releaseGpu();
  CHECK(!source.acquire(const_cast<SourceFrame&>(capture.frame())));
  CHECK(capture.waitForPattern(500, 300, 3));

  std::printf("process exit\n");
  first.kill();
  CHECK(capture.waitForNothing(3000));
  CHECK(!source.hookedWindow());
  CHECK(source.facts().mode.empty() && source.facts().api.empty());

  std::printf("restart with a new pid\n");
  Fixture second(options, job);
  CHECK(second.ready());
  source.setTarget(second.subject(options));
  CHECK(capture.waitForPattern(320, 180, 0));
  CHECK_EQ(source.helperLaunches(), 2u);
  checkFacts(capture, options, second.window());
}

int run(const Options& options)
{
  test::TestDevice device;
  if (!device.valid()) {
    std::printf("no Direct3D 11 device\n");
    return 77;
  }
  std::string error;
  const auto payload = HookPayload::open(options.payload, error);
  if (!payload) {
    std::printf("payload: %s\n", error.c_str());
    return 1;
  }
  const UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));

  Fixture fixture(options, job.get());
  if (!fixture.ready()) {
    const DWORD code = fixture.exitCode();
    std::printf("fixture did not start (exit code %lu)\n", code);
    return code == 77 ? 77 : 1;
  }
  RECT client = {};
  GetClientRect(fixture.window(), &client);
  if (options.minimized)
    ShowWindow(fixture.window(), SW_SHOWMINNOACTIVE);

  {
    Capture capture(device, payload, options);
    CHECK(!capture.tick());
    std::printf("first hook\n");
    capture.source().setTarget(fixture.subject(options));
    if (options.minimized) {
      // Some presentation models stop presenting while minimized, so a capture
      // may only start afterwards; attaching must work in both cases.
      capture.waitFor([&] { return capture.tick(); }, 3000);
      std::printf("  captured while minimized: %s\n", capture.source().size().valid() ? "yes" : "no");
      CHECK_EQ(capture.source().helperLaunches(), 1u);
      ShowWindow(fixture.window(), SW_SHOWNOACTIVATE);
    }
    const bool captured =
        capture.waitForPattern(static_cast<uint32_t>(client.right), static_cast<uint32_t>(client.bottom), 0);
    CHECK(captured);
    if (captured) {
      checkFacts(capture, options, fixture.window());
      if (options.lifecycle)
        runLifecycle(capture, fixture, options, job.get());
    }
    std::printf("slowest renderTick + acquire: %lld us\n", static_cast<long long>(capture.slowestTickUs()));
  }
  // Destroying the source leaves the program alone.
  if (!options.lifecycle) {
    Sleep(100);
    CHECK(fixture.running());
  }
  return shardtest::gFailures ? 1 : 0;
}

} // namespace

int main(int argc, char** argv)
{
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (argc < 4)
    return 2;
  Options options;
  options.payload = argv[1];
  options.fixture = fs::absolute(argv[2]).make_preferred();
  options.api = argv[3];
  // Nothing but our own fixtures, whatever the command line says.
  if (options.fixture.filename().string().rfind("shard_hook_fixture_", 0) != 0)
    return 2;
  for (int i = 4; i < argc; ++i) {
    const std::string option = argv[i];
    if (option == "memory") options.memory = true;
    else if (option == "force-memory") options.forceMemory = true;
    else if (option == "lifecycle") options.lifecycle = true;
    else if (option == "minimized") options.minimized = true;
    else if (option == "scrgb") options.space = gpu::ColorSpace::Scrgb;
    else if (option == "pq") options.space = gpu::ColorSpace::Hdr10Pq;
    else if (option.rfind("fixture:", 0) == 0)
      options.fixtureFlags.emplace_back(option.begin() + 8, option.end());
    else return 2;
  }
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  logStart();
  const int result = run(options);
  logStop();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return result;
}

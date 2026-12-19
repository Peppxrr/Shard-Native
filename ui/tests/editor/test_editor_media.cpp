// EditorMedia on the real media engine: a generated clip is played, read for
// stills, renamed while it is open and exported with the real worker.
#include "../ui_test_util.h"

#include "editor/editor_media.h"
#include "editor/model.h"
#include "fixture.h"
#include "services/text.h"

#include <cmath>
#include <cstdio>
#include <optional>

using namespace shard;
using namespace shard::ui;
using namespace shard::ui::editor;

namespace {

constexpr int kFps = 60;

std::unique_ptr<EditorMedia> openClip(Runtime& ui, const std::string& path)
{
  auto media = createEditorMedia(ui.renderer(), [&ui] { runtime::post([&ui] { ui.requestFrame(); }); }, SHARD_EXPORT_WORKER);
  media->setMuted(true); // somebody may be sitting in front of this computer
  media->open(path);
  CHECK(uitest::waitFor(ui, [&] { return media->update(), media->state() != EditorMedia::State::Loading; }));
  CHECK(media->state() == EditorMedia::State::Ready);
  return media;
}

void testPlayback(Runtime& ui, EditorMedia& media, const State& edit)
{
  media.setPlan(toPlan(edit));
  media.seek(1);
  CHECK(uitest::waitFor(ui, [&] { return media.update(), !media.surface().empty() && std::abs(media.position() - 1) < 0.05; }));
  const uint64_t first = media.surface().version();

  media.play();
  CHECK(uitest::waitFor(ui, [&] { return media.update(), media.position() > 1.5; }));
  media.pause();
  media.update();
  CHECK(media.surface().version() > first);
  CHECK(!media.playing());
  CHECK(media.report().framesPresented > 5);
}

void testStills(Runtime& ui, EditorMedia& media)
{
  const std::vector<double> times = {0, 1, 3}; // key frames, where stills are exact
  std::vector<int> numbers(times.size(), -1);
  size_t arrived = 0;
  const auto job = media.stills(times, 320, 180, [&](size_t index, media::Image&& image) {
    numbers[index] = fixture::frameNumber(image);
    ++arrived;
  });
  CHECK(uitest::waitFor(ui, [&] { return arrived == times.size(); }));
  for (size_t i = 0; i < times.size(); ++i)
    CHECK_EQ(numbers[i], static_cast<int>(times[i] * kFps));

  // Nothing arrives after a cancel.
  auto cancelled = media.stills(times, 320, 180, [&](size_t, media::Image&&) { ++arrived; });
  cancelled.cancel();
  for (int i = 0; i < 20; ++i)
    ui.step(0.02);
  CHECK_EQ(arrived, times.size());
}

void testRename(Runtime& ui, EditorMedia& media, const std::filesystem::path& from, const std::filesystem::path& to)
{
  media.seek(2);
  CHECK(uitest::waitFor(ui, [&] { return media.update(), std::abs(media.position() - 2) < 0.05; }));
  media.close();
  std::error_code ec;
  std::filesystem::rename(from, to, ec);
  CHECK(!ec);
  media.open(fixture::utf8(to));
  CHECK(uitest::waitFor(ui, [&] { return media.update(), media.state() == EditorMedia::State::Ready; }));
  CHECK(uitest::waitFor(ui, [&] { return media.update(), std::abs(media.position() - 2) < 0.05; }));
}

void testExport(Runtime& ui, EditorMedia& media, State edit, const std::filesystem::path& folder)
{
  // Keep the second second and the last one, with the gap between them.
  edit = splitLinkedClips(edit, 1);
  edit = splitLinkedClips(edit, 2);
  edit = splitLinkedClips(edit, 3);
  edit = deleteClip(edit, kVideo, edit.video[0].id);
  edit = deleteClip(edit, kVideo, edit.video[1].id);
  const TimeRange range = exportRange(edit);
  CHECK(std::abs(range.duration() - 3) < 0.02);

  contract::ExportSettings settings;
  settings.encoder = "libx264"; // the graphics card may be busy with a game
  settings.targetMb = 10;
  std::optional<ExportResult> result;
  double percent = -1;
  std::string error;
  auto progress = [&](const ExportProgress& p) {
    CHECK(p.percent >= percent - 1e-9);
    percent = p.percent;
  };
  CHECK(media.startExport(toPlan(edit), settings, fixture::utf8(folder), progress, [&](const ExportResult& r) { result = r; }, error));
  for (int i = 0; i < 20 && !result; ++i)
    uitest::waitFor(ui, [&] { return result.has_value(); });
  CHECK(result && result->ok);
  if (!result || !result->ok) {
    std::fprintf(stderr, "export: %s\n", result ? result->error.c_str() : "no answer");
    return;
  }
  CHECK(percent > 0);
  const auto frames = fixture::decodeVideo(services::toPath(result->path));
  CHECK(std::abs(static_cast<int>(frames.size()) - 3 * kFps) <= 2);
  auto numberAt = [&](double seconds) {
    for (const auto& frame : frames)
      if (frame.seconds >= seconds - 1e-6)
        return frame.number;
    return -2;
  };
  CHECK(std::abs(numberAt(0.5) - 90) <= 1);
  CHECK_EQ(numberAt(1.5), -1); // the gap is black
  CHECK(std::abs(numberAt(2.5) - 210) <= 1);

  // Cancelling ends with a result that says so, and leaves no file.
  result.reset();
  CHECK(media.startExport(toPlan(edit), settings, fixture::utf8(folder / "cancelled"), {}, [&](const ExportResult& r) { result = r; }, error));
  media.cancelExport();
  CHECK(uitest::waitFor(ui, [&] { return result.has_value(); }));
  CHECK(result && !result->ok && result->cancelled);
  std::error_code ec;
  CHECK(!std::filesystem::exists(folder / "cancelled", ec) || std::filesystem::is_empty(folder / "cancelled", ec));
}

} // namespace

int main()
{
  const shardtest::TempDir dir;
  fixture::Options clip;
  clip.fps = kFps;
  clip.frames = 4 * kFps;
  clip.audio = {{.title = "Game"}, {.title = "Microphone", .frequency = 880}};
  const auto path = dir.path / "clip.mp4";
  std::string error;
  if (!fixture::writeClip(path, clip, error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 1;
  }

  RuntimeOptions options;
  options.assets = SHARD_TEST_ASSETS;
  options.offscreen = options.software = true;
  const auto ui = Runtime::create(options, error);
  CHECK(ui != nullptr);
  if (!ui)
    return 1;
  {
    const auto missing = createEditorMedia(ui->renderer(), {}, SHARD_EXPORT_WORKER);
    missing->open(fixture::utf8(dir.path / "nothing.mp4"));
    CHECK(uitest::waitFor(*ui, [&] { return missing->update(), missing->state() == EditorMedia::State::Failed; }));
    CHECK(!missing->error().empty());
  }
  auto media = openClip(*ui, fixture::utf8(path));
  if (media->state() == EditorMedia::State::Ready) {
    const media::MediaInfo info = media->info();
    CHECK(std::abs(info.durationSec - 4) < 0.1);
    CHECK_EQ(info.audio.size(), size_t(2));
    std::vector<contract::AudioTrackInfo> tracks;
    for (const media::AudioStreamDesc& stream : info.audio) {
      contract::AudioTrackInfo track;
      track.streamIndex = stream.streamIndex;
      track.audioIndex = stream.audioIndex;
      tracks.push_back(track);
    }
    const State edit = createState(4, tracks);
    testPlayback(*ui, *media, edit);
    testStills(*ui, *media);
    testRename(*ui, *media, path, dir.path / "renamed.mp4");
    testExport(*ui, *media, edit, dir.path / "out");
  }
  media.reset();
  std::printf("%d checks, %d failures\n", shardtest::gChecks, shardtest::gFailures);
  return shardtest::gFailures ? 1 : 0;
}

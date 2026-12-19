#include "editor/clip_media.h"

#include "app/app.h"
#include "runtime/runtime.h"
#include "runtime/tasks.h"
#include "services/fake_services.h"
#include "widgets/player.h"

#include <algorithm>

namespace shard::ui::editor {

namespace {

constexpr const char *kVolume = "player.volume", *kMuted = "player.muted";

double volume() { return std::clamp(app::recall(kVolume, 1.0), 0.0, 1.0); }
bool muted() { return app::recall(kMuted, false); }

uint32_t seedOf(const std::string& text)
{
  uint32_t seed = 0;
  for (const char c : text)
    seed = services::fakeHash(seed ^ static_cast<unsigned char>(c));
  return seed;
}

} // namespace

std::unique_ptr<EditorMedia> createClipMedia(Runtime& runtime, const contract::ClipRecord& clip)
{
  if (dynamic_cast<services::FakeServices*>(&app::services())) {
    media::MediaInfo info;
    info.durationSec = clip.durationMs / 1000;
    info.sizeBytes = static_cast<int64_t>(clip.sizeBytes);
    media::VideoStreamDesc video;
    video.width = clip.width.value_or(1920);
    video.height = clip.height.value_or(1080);
    video.fps = clip.fps.value_or(60);
    info.video = video;
    return createSampleMedia(seedOf(clip.id), info, [] { return runtime::now(); });
  }
  Runtime* rt = &runtime;
  return createEditorMedia(runtime.renderer(), [rt] { runtime::post([rt] { rt->requestFrame(); }); });
}

void connectSound(PlayerElement& player, std::function<EditorMedia*()> media)
{
  const auto show = [&player, media] {
    player.setVolume(volume(), muted());
    if (EditorMedia* target = media()) {
      target->setVolume(volume());
      target->setMuted(muted());
    }
  };
  player.actions.volume = [show](double value) {
    app::remember(kVolume, value);
    if (value > 0)
      app::remember(kMuted, false); // turning it up is meant to be heard
    show();
  };
  player.actions.mute = [show](bool on) {
    app::remember(kMuted, on);
    show();
  };
  player.actions.rate = [media](double rate) {
    if (EditorMedia* target = media())
      target->setRate(rate);
  };
  show();
}

void applySound(PlayerElement& player, EditorMedia& media)
{
  player.setVolume(volume(), muted());
  player.setRate(1);
  media.setVolume(volume());
  media.setMuted(muted());
}

void copyPlaybackReport(const contract::ClipRecord& clip, const EditorMedia& media)
{
  const PlaybackReport report = media.report();
  app::services().diagnostics().copyPlaybackReport(clip.id, {{"decoder", report.decoder},
                                                             {"hardware", report.hardware},
                                                             {"framesDecoded", report.framesDecoded},
                                                             {"framesPresented", report.framesPresented},
                                                             {"framesDropped", report.framesDropped},
                                                             {"lastSeekMs", report.lastSeekMs},
                                                             {"position", media.position()}});
}

} // namespace shard::ui::editor

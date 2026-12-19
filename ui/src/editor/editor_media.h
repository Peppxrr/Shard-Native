// What the editor and the library's viewer need from the media engine for one
// clip: a player, stills for the filmstrip and the export. createEditorMedia() runs
// shard/media and the shard-export worker; createSampleMedia() draws test
// pictures for the sample library, screenshots and tests.
#pragma once

#include "render/video_surface.h"
#include "services/async.h"

#include "shard/contract/settings.h"
#include "shard/media/previews.h"
#include "shard/media/types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui {
class Renderer;
}

namespace shard::ui::editor {

struct ExportProgress {
  std::string phase; // "Preparing export", "Encoding", ...
  double percent = 0;
  std::optional<double> secondsLeft;
};

struct ExportResult {
  bool ok = false;
  bool cancelled = false;
  std::string error; // for the user
  std::string path;
  double sizeMb = 0;
  bool overTarget = false;
};

struct PlaybackReport {
  std::string decoder;
  bool hardware = false;
  uint64_t framesDecoded = 0, framesPresented = 0, framesDropped = 0;
  double lastSeekMs = 0;
};

// UI thread only. Callbacks run on the UI thread.
class EditorMedia {
public:
  enum class State { Loading, Ready, Failed };

  virtual ~EditorMedia() = default;

  // --- the file --------------------------------------------------------------
  virtual void open(const std::string& path) = 0;
  // Names the file without playing it: enough for stills and an export.
  virtual void setFile(const std::string& path) = 0;
  // Lets go of the file, for example to rename it. open() starts again where
  // it was.
  virtual void close() = 0;
  virtual State state() const = 0;
  virtual std::string error() const = 0; // why it failed, for the user
  virtual media::MediaInfo info() const = 0; // once Ready

  // --- playback --------------------------------------------------------------
  // Keeps the position and whether it plays.
  virtual void setPlan(const media::TimelinePlan& plan) = 0;
  virtual void play() = 0;
  virtual void pause() = 0;
  virtual bool playing() const = 0;
  virtual bool ended() const = 0;
  virtual void seek(double seconds) = 0; // timeline seconds
  virtual void step(int frames) = 0;
  virtual double position() const = 0;
  virtual void setVolume(double volume) = 0; // 0..1
  virtual void setMuted(bool muted) = 0;
  virtual void setRate(double rate) = 0; // 0.25..2
  virtual void setLoop(bool loop) = 0;   // starts over at the end
  // Takes the newest picture into surface(). Call before every frame; true
  // when the state, the position or the picture changed.
  virtual bool update() = 0;
  virtual VideoSurface& surface() = 0;
  virtual PlaybackReport report() const = 0;

  // --- stills ----------------------------------------------------------------
  // The source at `times` (seconds, sorted), fitted into the size. `frame`
  // runs once per still that could be read, in any order.
  virtual services::CancelToken stills(std::vector<double> times, int maxWidth, int maxHeight,
                                       std::function<void(size_t index, media::Image&& image)> frame) = 0;

  // --- export ----------------------------------------------------------------
  // One at a time. False with `error` when it could not start; `done` comes
  // exactly once otherwise, also after cancelExport().
  virtual bool startExport(const media::TimelinePlan& plan, const contract::ExportSettings& settings,
                           const std::string& outputDir, std::function<void(const ExportProgress&)> progress,
                           std::function<void(const ExportResult&)> done, std::string& error) = 0;
  virtual void cancelExport() = 0;
};

// `wake` may be called from any thread when update() has something new; it
// must only ask for a frame. `worker` is the shard-export program; without one
// it is looked for beside the app.
std::unique_ptr<EditorMedia> createEditorMedia(Renderer& renderer, std::function<void()> wake, std::string worker = {});

// Pictures and sound drawn from `seed`, a clip of `duration` seconds with the
// given audio streams. Time comes from `clock` (seconds), so screenshots and
// tests can hold it still.
std::unique_ptr<EditorMedia> createSampleMedia(uint32_t seed, const media::MediaInfo& info, std::function<double()> clock);

} // namespace shard::ui::editor

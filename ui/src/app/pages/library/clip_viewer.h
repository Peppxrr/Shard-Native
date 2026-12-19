// The clip that is open in the library: its media, the player showing it and
// the keys that move it. The page decides where the player is and what can be
// done with the clip.
#pragma once

#include "editor/editor_media.h"
#include "runtime/tasks.h"
#include "widgets/player.h"

#include "shard/contract/rpc.h"

#include <memory>
#include <string>

namespace shard::ui {
class Runtime;
}

namespace shard::ui::app {

class ClipViewer {
public:
  ClipViewer(Runtime& runtime, PlayerElement& player);
  ~ClipViewer();

  // Without `play` it stands still on the first picture.
  void show(const contract::ClipRecord& clip, bool play);
  void close();
  bool isOpen() const { return !clip_.id.empty(); }
  const contract::ClipRecord& clip() const { return clip_; }
  // The same clip with other facts, for example a new name.
  void update(const contract::ClipRecord& clip);

  // Closes the file, so that it can be renamed or deleted, and opens it again
  // where it was. Nothing plays in between.
  void release();
  void restore();

  bool playing() const { return wanted_; }
  void toggle();
  void play(bool on);
  void seekBy(double seconds);
  void step(int frames);

  // Before every frame; true asks for another one.
  bool frame();
  void copyReport() const;

private:
  enum class Phase { Closed, Waiting, Loading, Ready, Failed };
  void open();
  void showTime();
  double length() const;

  Runtime& runtime_;
  PlayerElement& player_;
  contract::ClipRecord clip_;
  std::unique_ptr<editor::EditorMedia> media_;
  Phase phase_ = Phase::Closed;
  runtime::TimerId openTimer_ = 0;
  double shownAt_ = -10, openedAt_ = 0, time_ = 0;
  bool wanted_ = false;   // it plays, or will once it can
  bool released_ = false; // the file is closed for a moment
};

} // namespace shard::ui::app

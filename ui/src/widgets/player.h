// <shard-player/>: a video and its controls: play, time, seek bar, volume,
// speed and full screen. It shows what the page tells it and reports what the
// user wants through `actions`; the page owns the media.
//
// Below 560dp the seek bar gets a row of its own. Full screen makes the element
// cover the window, and the window the screen; the controls then lie over the
// picture and go away while the mouse rests.
#pragma once

#include "render/video_surface.h"
#include "runtime/element_ref.h"
#include "runtime/elements/element.h"
#include "runtime/listeners.h"
#include "runtime/tasks.h"
#include "widgets/video.h"

#include <functional>
#include <memory>
#include <string>

namespace shard::ui {

class PlayerElement final : public BoxElement {
public:
  enum class State { Loading, Ready, Error };
  struct Actions {
    std::function<void()> toggle;            // play or pause
    std::function<void(double part)> seek;   // 0 to 1, also while dragging
    std::function<void(double)> volume;      // 0 to 1
    std::function<void(bool)> mute;
    std::function<void(double)> rate;
    std::function<void(bool)> fullscreen;    // it was entered or left
  };

  explicit PlayerElement(const Rml::String& tag);
  ~PlayerElement() override;

  static PlayerElement* from(Rml::Element* element) { return dynamic_cast<PlayerElement*>(element); }

  Actions actions;

  // The picture. Null shows nothing; it must outlive the element or be unset.
  void setSurface(const VideoSurface* surface);
  // A picture file until the video has one of its own.
  void setPoster(const std::string& path);
  // `text` is shown over the picture: what is loading, or why it failed.
  void setState(State state, const std::string& text = {});
  void setPlaying(bool playing);
  // `part` of the whole, and the two times as they should be written.
  void setTime(double part, const std::string& time, const std::string& length);
  void setVolume(double volume, bool muted);
  void setRate(double rate);

  bool fullscreen() const { return fullscreen_; }
  void setFullscreen(bool on);
  // Shows for a moment that it plays or stands still now.
  void flash(bool playing);

  bool settle(float scale) override;

protected:
  void OnUpdate() override;

private:
  void build();
  Rml::Element* iconButton(Rml::Element* parent, const char* icon, std::function<void()> click);
  void label(Rml::Element* button, const char* icon, const char* text);
  void seekTo(Rml::Event& event);
  void showControls();
  void controlsTimer();
  bool controlsBusy();
  bool coverWindow();

  Rml::Element *stage_ = nullptr, *poster_ = nullptr, *feedback_ = nullptr, *status_ = nullptr;
  Rml::Element *controls_ = nullptr, *transport_ = nullptr, *time_ = nullptr, *total_ = nullptr;
  Rml::Element *seek_ = nullptr, *fill_ = nullptr, *thumb_ = nullptr, *volume_ = nullptr, *rate_ = nullptr;
  Rml::Element *play_ = nullptr, *mute_ = nullptr, *full_ = nullptr;
  VideoElement* video_ = nullptr;
  Listeners listeners_;
  runtime::TimerId hideTimer_ = 0, flashTimer_ = 0, watchTimer_ = 0;
  float part_ = -1;
  bool playing_ = false, muted_ = false, tight_ = false;
  std::shared_ptr<void> layoutHook_; // while in full screen
  std::shared_ptr<void> hiddenCursor_, screenOn_;
  Rml::Vector2f covered_;            // where the area begins that it is placed in
  bool covers_ = false;
  bool fullscreen_ = false, wasFullscreen_ = false, windowFollowed_ = false;
};

} // namespace shard::ui

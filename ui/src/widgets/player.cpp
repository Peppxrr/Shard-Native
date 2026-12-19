#include "widgets/player.h"

#include "platform/window.h"
#include "runtime/runtime.h"
#include "widgets/control.h"
#include "widgets/overlays.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace shard::ui {

namespace {

constexpr float kTight = 560; // dp; less than this is too little for one row
constexpr double kHidePlaying = 3.2, kHidePaused = 5, kFlash = 0.45;
constexpr std::array kRates = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0};

} // namespace

PlayerElement::PlayerElement(const Rml::String& tag) : BoxElement(tag)
{
  SetAttribute("data-shard-component", "player");
  SetAttribute("data-size-container", "");
  build();
  setState(State::Loading);
  setPlaying(false);
  setVolume(1, false);
  setTime(0, "0:00", "0:00");
  SetAttribute("data-fullscreen", "false");
  SetAttribute("data-controls-visible", "true");
}

PlayerElement::~PlayerElement()
{
  runtime::cancelTimer(hideTimer_);
  runtime::cancelTimer(flashTimer_);
  runtime::cancelTimer(watchTimer_);
}

void PlayerElement::build()
{
  stage_ = dom::addSlot(this, "div", "player-stage", "player__stage");
  video_ = static_cast<VideoElement*>(dom::addSlot(stage_, "shard-video", "player-video", "player__video"));
  poster_ = dom::add(stage_, "shard-image", "player__poster");
  poster_->SetAttribute("fit", "contain");
  feedback_ = dom::addSlot(stage_, "div", "player-feedback", "player__feedback");
  dom::add(feedback_, "shard-icon");
  status_ = dom::addSlot(stage_, "div", "player-status", "player__status");
  dom::add(status_, "span");
  listeners_.add(stage_, "click", [this](Rml::Event&) {
    if (actions.toggle)
      actions.toggle();
  });
  // The two clicks before it have started and stopped the video again.
  listeners_.add(stage_, "dblclick", [this](Rml::Event&) { setFullscreen(!fullscreen_); });

  controls_ = dom::addSlot(this, "div", "player-controls", "player__controls");
  transport_ = dom::addSlot(controls_, "div", "player-transport", "player__transport");
  play_ = iconButton(transport_, "play", [this] {
    if (actions.toggle)
      actions.toggle();
  });
  play_->SetAttribute("data-shortcut", "Space");
  Rml::Element* times = dom::addSlot(transport_, "div", "player-time", "player__time");
  time_ = dom::add(times, "span");
  total_ = dom::add(times, "span", "player__total");

  seek_ = dom::addSlot(transport_, "div", "player-seek", "player__seek");
  seek_->SetAttribute("aria-label", "Position");
  Rml::Element* track = dom::add(seek_, "div", "slider__track");
  fill_ = dom::add(track, "div", "slider__fill");
  thumb_ = dom::add(track, "div", "slider__thumb");
  listeners_.add(seek_, "mousedown", [this](Rml::Event& event) {
    if (event.GetParameter("button", 0) == 0)
      seekTo(event);
  });
  listeners_.add(seek_, "drag", [this](Rml::Event& event) { seekTo(event); });

  mute_ = iconButton(transport_, "volume-2", [this] {
    if (actions.mute)
      actions.mute(!muted_);
  });
  volume_ = dom::addSlot(transport_, "shard-slider", "player-volume", "player__volume");
  volume_->SetAttribute("min", "0");
  volume_->SetAttribute("max", "1");
  volume_->SetAttribute("step", "0.05");
  volume_->SetAttribute("aria-label", "Volume");
  volume_->SetAttribute("title", "Volume. Double-click for 100%.");
  const auto volume = [this](double value) {
    if (actions.volume)
      actions.volume(std::clamp(value, 0.0, 1.0));
  };
  listeners_.add(volume_, "change", [volume](Rml::Event& event) { volume(event.GetParameter("value", 1.0)); });
  listeners_.add(volume_, "dblclick", [volume](Rml::Event&) { volume(1); });

  Rml::Element* speed = dom::addSlot(transport_, "div", "player-speed", "player__speed");
  rate_ = dom::add(speed, "shard-select");
  rate_->SetAttribute("value", "1");
  rate_->SetAttribute("aria-label", "Speed");
  rate_->SetAttribute("title", "Speed");
  for (const double rate : kRates) {
    Rml::Element* option = dom::add(rate_, "option");
    option->SetAttribute("value", numberText(rate));
    dom::setText(option, numberText(rate) + "\xc3\x97");
  }
  listeners_.add(rate_, "change", [this](Rml::Event& event) {
    if (actions.rate)
      actions.rate(event.GetParameter("value", 1.0));
  });
  full_ = iconButton(transport_, "maximize", [this] { setFullscreen(!fullscreen_); });
  label(full_, "maximize", "Full screen");

  for (const char* event : {"mousemove", "mousedown", "keydown"})
    listeners_.add(this, event, [this](Rml::Event&) {
      if (fullscreen_)
        showControls();
    });
}

Rml::Element* PlayerElement::iconButton(Rml::Element* parent, const char* icon, std::function<void()> click)
{
  Rml::Element* button = dom::add(parent, "button");
  button->SetAttribute("variant", "icon");
  button->SetAttribute("icon", icon);
  listeners_.add(button, "click", [click = std::move(click)](Rml::Event&) { click(); });
  return button;
}

void PlayerElement::label(Rml::Element* button, const char* icon, const char* text)
{
  dom::attribute(button, "icon", icon);
  dom::attribute(button, "aria-label", text);
  dom::attribute(button, "title", text);
}

// --- what it shows -----------------------------------------------------------

void PlayerElement::setSurface(const VideoSurface* surface) { video_->setSurface(surface); }

void PlayerElement::setPoster(const std::string& path) { dom::attribute(poster_, "src", path); }

void PlayerElement::setState(State state, const std::string& text)
{
  dom::attribute(this, "data-shard-state", state == State::Ready ? "ready" : state == State::Error ? "error" : "loading");
  dom::attribute(status_, "data-shard-slot", state == State::Ready ? "player-status" : state == State::Error ? "player-error" : "player-loading");
  dom::setText(status_->GetChild(0), text);
  dom::flag(status_, "data-shown", !text.empty());
  dom::flag(play_, "disabled", state != State::Ready);
}

void PlayerElement::setPlaying(bool playing)
{
  const bool changed = playing != playing_;
  playing_ = playing;
  if (changed && fullscreen_)
    showControls();
  screenOn_ = playing ? Overlays::get().runtime().keepScreenOn() : nullptr;
  // Nobody wants to hear a video whose window went to the tray.
  if (playing && !watchTimer_)
    watchTimer_ = runtime::every(0.5, [this] {
      const Window* window = Overlays::get().runtime().window();
      if (window && !window->state().visible && playing_ && actions.toggle)
        actions.toggle();
    });
  else if (!playing)
    runtime::cancelTimer(std::exchange(watchTimer_, 0));
  dom::attribute(this, "data-playing", playing ? "true" : "false");
  label(play_, playing ? "pause" : "play", playing ? "Pause" : "Play");
}

void PlayerElement::setTime(double part, const std::string& time, const std::string& length)
{
  dom::setText(time_, time);
  dom::setText(total_, " / " + length);
  // A tenth of a pixel on any screen is less than this.
  const float percent = std::round(static_cast<float>(std::clamp(part, 0.0, 1.0)) * 100000) / 1000;
  if (percent == part_)
    return;
  part_ = percent;
  fill_->SetProperty(Rml::PropertyId::Width, Rml::Property(percent, Rml::Unit::PERCENT));
  thumb_->SetProperty(Rml::PropertyId::Left, Rml::Property(percent, Rml::Unit::PERCENT));
}

void PlayerElement::setVolume(double volume, bool muted)
{
  muted_ = muted;
  setValue(volume_, numberText(volume));
  label(mute_, muted || volume <= 0 ? "volume-x" : "volume-2", muted ? "Unmute" : "Mute");
  dom::attribute(mute_, "aria-pressed", muted ? "true" : "false");
}

void PlayerElement::setRate(double rate) { setValue(rate_, numberText(rate)); }

void PlayerElement::flash(bool playing)
{
  dom::attribute(feedback_->GetChild(0), "name", playing ? "play-filled" : "pause-filled");
  dom::flag(feedback_, "data-shown", true);
  runtime::cancelTimer(flashTimer_);
  runtime::cancelTimer(watchTimer_);
  flashTimer_ = runtime::after(kFlash, [this] {
    flashTimer_ = 0;
    dom::flag(feedback_, "data-shown", false);
  });
}

void PlayerElement::seekTo(Rml::Event& event)
{
  const float width = seek_->GetClientWidth() - seek_->GetBox().GetEdge(Rml::BoxArea::Padding, Rml::BoxEdge::Left) * 2;
  const float left = seek_->GetAbsoluteOffset(Rml::BoxArea::Content).x;
  if (width > 0 && actions.seek && GetAttribute<Rml::String>("data-shard-state", "") == "ready")
    actions.seek(std::clamp((event.GetParameter("mouse_x", 0.f) - left) / width, 0.f, 1.f));
}

// --- sizes -------------------------------------------------------------------

bool PlayerElement::settle(float scale)
{
  const bool changed = BoxElement::settle(scale);
  const bool tight = GetBox().GetSize(Rml::BoxArea::Border).x / scale < kTight;
  if (tight == tight_)
    return changed;
  tight_ = tight;
  dom::flag(this, "data-tight", tight);
  Rml::ElementPtr seek = seek_->GetParentNode()->RemoveChild(seek_);
  if (tight)
    controls_->InsertBefore(std::move(seek), transport_);
  else
    transport_->InsertBefore(std::move(seek), mute_);
  return true;
}

// --- full screen -------------------------------------------------------------

void PlayerElement::setFullscreen(bool on)
{
  if (on == fullscreen_)
    return;
  fullscreen_ = on;
  windowFollowed_ = false;
  if (Window* window = Overlays::get().runtime().window()) {
    if (on)
      wasFullscreen_ = window->state().fullscreen;
    if (!wasFullscreen_)
      window->setFullscreen(on);
  }
  dom::attribute(this, "data-fullscreen", on ? "true" : "false");
  covers_ = false;
  layoutHook_ = on ? Overlays::get().runtime().onLayout([this] { return coverWindow(); }) : nullptr;
  if (!on)
    for (const auto id : {Rml::PropertyId::Left, Rml::PropertyId::Top, Rml::PropertyId::Width, Rml::PropertyId::Height})
      RemoveProperty(id);
  label(full_, on ? "window-restore" : "maximize", on ? "Leave full screen" : "Full screen");
  showControls();
  if (actions.fullscreen)
    actions.fullscreen(on);
}

// RmlUi places even fixed elements inside the nearest positioned ancestor, the
// area beside the sidebar.
bool PlayerElement::coverWindow()
{
  Rml::Element* area = GetOffsetParent();
  const Rml::Context* context = GetContext();
  if (!fullscreen_ || !area || !context)
    return false;
  const Rml::Vector2f origin = area->GetAbsoluteOffset(Rml::BoxArea::Padding);
  const Rml::Vector2f size(context->GetDimensions());
  if (covers_ && origin == covered_ && size == GetBox().GetSize(Rml::BoxArea::Border))
    return false;
  covers_ = true;
  covered_ = origin;
  SetProperty(Rml::PropertyId::Left, Rml::Property(-origin.x, Rml::Unit::PX));
  SetProperty(Rml::PropertyId::Top, Rml::Property(-origin.y, Rml::Unit::PX));
  SetProperty(Rml::PropertyId::Width, Rml::Property(size.x, Rml::Unit::PX));
  SetProperty(Rml::PropertyId::Height, Rml::Property(size.y, Rml::Unit::PX));
  return true;
}

void PlayerElement::OnUpdate()
{
  BoxElement::OnUpdate();
  // The window can also leave full screen on its own, for example through the
  // window manager.
  if (!fullscreen_)
    return;
  if (const Window* window = Overlays::get().runtime().window()) {
    if (window->state().fullscreen)
      windowFollowed_ = true;
    else if (windowFollowed_)
      runtime::post([self = ElementRef(this)] {
        if (auto* player = from(self.get()))
          player->setFullscreen(false);
      });
  }
}

void PlayerElement::showControls()
{
  dom::attribute(this, "data-controls-visible", "true");
  hiddenCursor_.reset();
  controlsTimer();
}

void PlayerElement::controlsTimer()
{
  runtime::cancelTimer(hideTimer_);
  hideTimer_ = 0;
  if (!fullscreen_)
    return;
  hideTimer_ = runtime::after(playing_ ? kHidePlaying : kHidePaused, [this] {
    hideTimer_ = 0;
    if (controlsBusy())
      controlsTimer();
    else if (fullscreen_) {
      dom::attribute(this, "data-controls-visible", "false");
      hiddenCursor_ = Overlays::get().runtime().hideCursor();
    }
  });
}

// Someone works with the controls by keyboard, or the speed menu is open.
bool PlayerElement::controlsBusy()
{
  const Rml::Element* focus = GetContext() ? GetContext()->GetFocusElement() : nullptr;
  return Overlays::get().top() || (focus && focus->IsPseudoClassSet("focus-visible") && dom::contains(controls_, focus));
}

} // namespace shard::ui

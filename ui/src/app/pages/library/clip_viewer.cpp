#include "app/pages/library/clip_viewer.h"

#include "app/app.h"
#include "app/format.h"
#include "editor/clip_media.h"
#include "runtime/runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace shard::ui::app {

namespace {

// Holding an arrow key down runs through many clips. Only one that stays for
// a moment is opened; the others show their thumbnail.
constexpr double kQuick = 0.4, kSettle = 0.15;
constexpr double kNoPicture = 1.5; // a file without a usable picture still plays

// "0:11.4"
std::string preciseClock(double seconds)
{
  const double tenths = std::floor(std::max(0.0, seconds) * 10 + 1e-6);
  char text[8];
  std::snprintf(text, sizeof text, ".%d", static_cast<int>(std::fmod(tenths, 10)));
  return clock(std::floor(tenths / 10)) + text;
}

} // namespace

ClipViewer::ClipViewer(Runtime& runtime, PlayerElement& player) : runtime_(runtime), player_(player)
{
  editor::connectSound(player_, [this] { return media_.get(); });
  player_.actions.toggle = [this] { toggle(); };
  player_.actions.seek = [this](double part) {
    if (phase_ != Phase::Ready)
      return;
    time_ = part * length();
    media_->seek(time_);
    showTime();
  };
}

ClipViewer::~ClipViewer()
{
  runtime::cancelTimer(openTimer_);
  player_.actions = {};
  player_.setSurface(nullptr);
}

void ClipViewer::show(const contract::ClipRecord& clip, bool play)
{
  const double now = runtime::now();
  const bool quick = isOpen() && now - shownAt_ < kQuick;
  close();
  clip_ = clip;
  shownAt_ = now;
  wanted_ = play;
  time_ = 0;
  player_.setPoster(clip.thumb);
  player_.setState(PlayerElement::State::Loading, "Loading preview");
  player_.setPlaying(play);
  showTime();
  phase_ = Phase::Waiting;
  if (quick)
    openTimer_ = runtime::after(kSettle, [this] {
      openTimer_ = 0;
      open();
    });
  else
    open();
}

void ClipViewer::open()
{
  media_ = editor::createClipMedia(runtime_, clip_);
  editor::applySound(player_, *media_);
  media_->setLoop(true);
  media_->open(clip_.path);
  if (wanted_)
    media_->play();
  player_.setSurface(&media_->surface());
  phase_ = Phase::Loading;
  openedAt_ = runtime::now();
  runtime::after(kNoPicture + 0.1, [] {}); // frame() looks again then
}

void ClipViewer::close()
{
  runtime::cancelTimer(std::exchange(openTimer_, 0));
  player_.setSurface(nullptr);
  player_.setPoster({});
  player_.setPlaying(false);
  media_.reset();
  clip_ = {};
  phase_ = Phase::Closed;
  wanted_ = released_ = false;
}

void ClipViewer::update(const contract::ClipRecord& clip)
{
  const bool moved = clip.path != clip_.path;
  clip_ = clip;
  if (!moved || !media_ || released_)
    return;
  release();
  restore();
}

void ClipViewer::release()
{
  if (!media_ || released_)
    return;
  if (phase_ == Phase::Ready)
    time_ = media_->position();
  media_->close();
  released_ = true;
}

void ClipViewer::restore()
{
  if (!std::exchange(released_, false) || !media_)
    return;
  media_->open(clip_.path);
  media_->seek(time_);
  if (wanted_)
    media_->play();
  if (phase_ == Phase::Failed) {
    phase_ = Phase::Loading;
    player_.setState(PlayerElement::State::Loading, "Loading preview");
  }
  openedAt_ = runtime::now();
  runtime_.requestFrame();
}

// --- playing -----------------------------------------------------------------

double ClipViewer::length() const
{
  const double measured = phase_ == Phase::Ready && !released_ ? media_->info().durationSec : 0;
  return measured > 0 ? measured : clip_.durationMs / 1000;
}

void ClipViewer::toggle()
{
  if (phase_ == Phase::Ready && !released_) {
    play(!wanted_);
    player_.flash(wanted_);
  }
}

void ClipViewer::play(bool on)
{
  if (!isOpen() || phase_ == Phase::Failed)
    return;
  wanted_ = on;
  player_.setPlaying(on);
  if (media_ && !released_) {
    if (on)
      media_->play();
    else
      media_->pause();
  }
  runtime_.requestFrame();
}

void ClipViewer::seekBy(double seconds)
{
  if (phase_ != Phase::Ready || released_)
    return;
  time_ = std::clamp(media_->position() + seconds, 0.0, std::max(0.0, length() - 0.05));
  media_->seek(time_);
  showTime();
  runtime_.requestFrame();
}

void ClipViewer::step(int frames)
{
  if (phase_ != Phase::Ready || released_)
    return;
  if (wanted_)
    play(false);
  media_->step(frames);
  runtime_.requestFrame();
}

bool ClipViewer::frame()
{
  if (!media_ || released_)
    return false;
  const bool changed = media_->update();
  if (phase_ == Phase::Loading) {
    const editor::EditorMedia::State state = media_->state();
    if (state == editor::EditorMedia::State::Failed) {
      phase_ = Phase::Failed;
      player_.setPlaying(false);
      player_.setState(PlayerElement::State::Error, media_->error().empty() ? "This clip cannot be played." : media_->error());
    } else if (state == editor::EditorMedia::State::Ready && (!media_->surface().empty() || runtime::now() - openedAt_ > kNoPicture)) {
      phase_ = Phase::Ready;
      player_.setState(PlayerElement::State::Ready);
      showTime();
    }
  }
  if (phase_ != Phase::Ready)
    return changed;
  if (const double now = media_->position(); now != time_) {
    time_ = now;
    showTime();
  }
  return changed || media_->playing();
}

void ClipViewer::showTime()
{
  const double whole = length();
  player_.setTime(whole > 0 ? time_ / whole : 0, preciseClock(time_), clock(whole));
}

void ClipViewer::copyReport() const
{
  if (media_)
    editor::copyPlaybackReport(clip_, *media_);
}

} // namespace shard::ui::app

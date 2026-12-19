// The window on Linux, on Wayland and X11. It has the title bar of the desktop,
// as in the old app: there is no way to draw one that moves, snaps and looks
// like those of every desktop. Only SDL is called here, so this file also
// compiles and runs on Windows, see SHARD_UI_SDL_WINDOW.
#include "platform/placement.h"
#include "platform/window.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace shard::ui {

namespace {

int rounded(float value) { return static_cast<int>(std::lround(value)); }

class SdlWindow final : public Window {
public:
  SdlWindow(const WindowOptions& options, WindowClient& client) : options_(options), client_(client) {}

  ~SdlWindow() override
  {
    if (window_)
      SDL_DestroyWindow(window_);
  }

  bool open(std::string& error)
  {
    // Wayland tells no window where it is, and lets none choose.
    placed_ = std::strcmp(SDL_GetCurrentVideoDriver(), "wayland") != 0;
    const std::vector<DisplayArea> areas = displays();
    if (areas.empty()) {
      error = SDL_GetError();
      return false;
    }
    const Placement start = firstPlace(areas);
    const SDL_PropertiesID properties = SDL_CreateProperties();
    SDL_SetStringProperty(properties, SDL_PROP_WINDOW_CREATE_TITLE_STRING, options_.title.c_str());
    SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, start.normal.w);
    SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, start.normal.h);
    if (placed_) {
      SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_X_NUMBER, start.normal.x);
      SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_Y_NUMBER, start.normal.y);
    }
    SDL_SetNumberProperty(properties, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER,
                          static_cast<Sint64>(SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                              (options_.opengl ? SDL_WINDOW_OPENGL : 0)));
    window_ = SDL_CreateWindowWithProperties(properties);
    SDL_DestroyProperties(properties);
    if (!window_) {
      error = SDL_GetError();
      return false;
    }
    if (start.maximized)
      SDL_MaximizeWindow(window_); // as soon as it is shown
    maximized_ = start.maximized;
    normal_.floating(start.normal, SDL_GetTicks());
    display_ = SDL_GetDisplayForWindow(window_);
    readSize();
    limitSize();
    return true;
  }

  SDL_Window* sdl() const override { return window_; }
  void* renderTarget() const override { return window_; }
  int width() const override { return width_; }
  int height() const override { return height_; }
  float scale() const override { return scale_; }
  const WindowState& state() const override { return state_; }
  bool systemFrame() const override { return true; }

  void show(bool activate) override
  {
    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_HIDDEN) {
      keepOnScreen();
      SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, activate ? "1" : "0");
      SDL_ShowWindow(window_);
      update();
      // On Wayland the window appears with its first picture.
      client_.windowResized(width_, height_, scale_);
      return;
    }
    if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED)
      SDL_RestoreWindow(window_);
    if (activate)
      SDL_RaiseWindow(window_);
  }

  void hide() override
  {
    savePlacement();
    SDL_HideWindow(window_); // SDL keeps maximised and full screen for the next time
    update();
  }

  void minimize() override { SDL_MinimizeWindow(window_); }
  void toggleMaximize() override
  {
    SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED ? SDL_RestoreWindow(window_) : SDL_MaximizeWindow(window_);
  }
  // Takes effect when the desktop agrees, a moment later.
  void setFullscreen(bool on) override { SDL_SetWindowFullscreen(window_, on); }

  void setTextInput(bool on) override
  {
    if (on == SDL_TextInputActive(window_))
      return;
    if (on) {
      SDL_StartTextInput(window_);
    } else {
      SDL_ClearComposition(window_);
      SDL_StopTextInput(window_);
    }
  }

  void setBackground(Rml::Colourb) override {} // no window edge is seen before its picture

  void savePlacement() override
  {
    if (options_.placementFile.empty())
      return;
    Placement out;
    out.normal = normal_.rect();
    out.maximized = maximized_;
    if (const auto all = displays(); !all.empty())
      out.scale = displayOf(out.normal, all).scale;
    writePlacement(options_.placementFile, out);
  }

  void update() override
  {
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window_);
    const bool hidden = flags & SDL_WINDOW_HIDDEN;
    WindowState next;
    // Nobody sees a window that is covered or on another workspace either.
    next.minimized = !hidden && (flags & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED));
    next.visible = !hidden && !next.minimized;
    next.active = flags & SDL_WINDOW_INPUT_FOCUS;
    next.maximized = flags & SDL_WINDOW_MAXIMIZED;
    next.fullscreen = flags & SDL_WINDOW_FULLSCREEN;
    if (hidden) {
      next.maximized = state_.maximized; // the flags come back with the window
      next.fullscreen = state_.fullscreen;
    } else if (!next.fullscreen) {
      maximized_ = next.maximized;
    }
    if (!(flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
      SDL_Rect now = {};
      SDL_GetWindowSize(window_, &now.w, &now.h);
      if (placed_)
        SDL_GetWindowPosition(window_, &now.x, &now.y);
      normal_.floating(now, SDL_GetTicks());
    } else {
      normal_.fixed(SDL_GetTicks());
    }
    if (next != state_) {
      state_ = next;
      client_.windowStateChanged(state_);
    }
    if (!state_.visible)
      return;
    if (const SDL_DisplayID display = SDL_GetDisplayForWindow(window_); display != display_) {
      display_ = display;
      client_.displayChanged();
    }
    const int oldWidth = width_, oldHeight = height_;
    const float oldScale = scale_;
    readSize();
    if (scale_ != oldScale)
      limitSize();
    if (width_ != oldWidth || height_ != oldHeight || scale_ != oldScale)
      client_.windowResized(width_, height_, scale_);
  }

private:
  // Window coordinates: pixels on X11, and on Wayland what the desktop's scale
  // makes larger or smaller. `scale` is how many of them are a dp.
  std::vector<DisplayArea> displays() const
  {
    std::vector<DisplayArea> out;
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    for (int i = 0; i < count; ++i) {
      DisplayArea area;
      if (!SDL_GetDisplayUsableBounds(ids[i], &area.work))
        continue;
      if (const float scale = SDL_GetDisplayContentScale(ids[i]); scale > 0)
        area.scale = scale;
      // Rectangles are those of the page. The title bar needs room above.
      const int bar = std::min(rounded(40 * area.scale), area.work.h / 4);
      area.work.y += bar;
      area.work.h -= bar;
      out.push_back(area);
    }
    SDL_free(ids);
    return out;
  }

  Placement firstPlace(const std::vector<DisplayArea>& areas) const
  {
    if (const auto saved = readPlacement(options_.placementFile))
      return fitPlacement(*saved, areas);
    float x = 0, y = 0;
    SDL_GetGlobalMouseState(&x, &y);
    const DisplayArea& area = displayOf({rounded(x), rounded(y), 1, 1}, areas);
    Placement out;
    out.scale = area.scale;
    out.normal.w = std::min(rounded(static_cast<float>(options_.width) * area.scale), area.work.w * 94 / 100);
    out.normal.h = std::min(rounded(static_cast<float>(options_.height) * area.scale), area.work.h * 94 / 100);
    out.normal.x = area.work.x + (area.work.w - out.normal.w) / 2;
    out.normal.y = area.work.y + (area.work.h - out.normal.h) / 2;
    return out;
  }

  // Its monitor can go while the window is in the tray.
  void keepOnScreen()
  {
    Placement before;
    before.normal = normal_.rect();
    const SDL_Rect after = fitPlacement(before, displays()).normal;
    if (!placed_ || SDL_RectsEqual(&before.normal, &after))
      return;
    SDL_SetWindowPosition(window_, after.x, after.y);
    SDL_SetWindowSize(window_, after.w, after.h);
  }

  void readSize()
  {
    int w = 0, h = 0;
    if (SDL_GetWindowSizeInPixels(window_, &w, &h) && w > 0 && h > 0) {
      width_ = w;
      height_ = h;
    }
    if (const float scale = SDL_GetWindowDisplayScale(window_); scale > 0)
      scale_ = scale;
  }

  void limitSize()
  {
    const std::vector<DisplayArea> areas = displays();
    if (areas.empty())
      return;
    const DisplayArea& area = displayOf(normal_.rect(), areas);
    SDL_SetWindowMinimumSize(window_, std::min(rounded(static_cast<float>(options_.minWidth) * area.scale), area.work.w),
                             std::min(rounded(static_cast<float>(options_.minHeight) * area.scale), area.work.h));
  }

  WindowOptions options_;
  WindowClient& client_;
  SDL_Window* window_ = nullptr;
  SDL_DisplayID display_ = 0;
  int width_ = 1, height_ = 1;
  float scale_ = 1;
  WindowState state_;
  FloatingRect normal_;
  bool placed_ = true;     // positions mean something
  bool maximized_ = false; // the last time it was not full screen
};

} // namespace

void Window::prepare()
{
  // The name of the desktop file: the task bar finds the icon by it.
  SDL_SetHint(SDL_HINT_APP_ID, "com.shard.app");
  // GLX, which SDL prefers on X11, cannot show decoded video without a copy.
  SDL_SetHint(SDL_HINT_VIDEO_FORCE_EGL, "1");
}

std::unique_ptr<Window> Window::create(const WindowOptions& options, WindowClient& client, std::string& error)
{
  auto window = std::make_unique<SdlWindow>(options, client);
  if (!window->open(error))
    return nullptr;
  return window;
}

} // namespace shard::ui

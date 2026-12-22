// Ties the window, the renderer and RmlUi together and runs the event loop.
// The main window has one Runtime, every other window its own, see
// openWindow(). Everything here belongs to the UI thread.
#pragma once

#include "platform/window.h"
#include "render/renderer.h"
#include "runtime/files.h"
#include "runtime/router.h"
#include "runtime/shortcuts.h"
#include "runtime/scroll_bars.h"
#include "runtime/system.h"
#include "runtime/tasks.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/StyleSheetContainer.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace shard::ui {

struct RuntimeOptions {
  std::filesystem::path assets; // empty: found automatically
  std::string userData;         // UTF-8; empty: nothing is read or written there
  std::string theme;            // instead of the one from the settings
  bool offscreen = false;       // no window, for screenshots and tests
  bool software = false;        // CPU rasteriser
  bool opengl = false;          // instead of Direct3D; always so on Linux
  int width = 1280, height = 800; // pixels, offscreen only
  float scale = 1.f;              // offscreen only
  bool activate = true;           // take the focus when the window opens
  bool hidden = false;            // start in the tray; the app shows the window later
  int windowWidth = 1280, windowHeight = 800; // dp, until the user changes it
  // Reload RML and RCSS when files change, F8 opens the RmlUi debugger. Only in
  // builds that read the assets from the source tree.
  bool dev = false;
  std::optional<std::string> updateFeed; // --update-feed, for update::openUpdateService()
  nlohmann::json fixture;         // --state: whatever the pages want to show in a screenshot
};

struct Theme {
  std::string name;                            // data-theme on <body>
  std::string rcss;                            // applied after every other style sheet
  std::string source = "theme.rcss";           // url() in `rcss` is relative to this
  std::vector<std::filesystem::path> overlays; // replace files by path, first wins
  std::map<std::string, std::string> attributes; // of <body> as well, until the next theme
  std::set<std::string> coloredIcons;            // icons drawn in their own colours instead of the text's
  std::string shell;                             // RML that takes the place of the shell document; empty: none
  Rml::Colourb background = {16, 16, 18, 255}; // behind the page while resizing
};

class Runtime;

// A window beside the main one.
struct WindowSetup {
  // Opening the same name again brings that window to the front. Its place is
  // remembered in <name>-window.json.
  std::string name;
  std::string title;
  int width = 980, height = 620;       // dp
  int minWidth = 480, minHeight = 360; // dp
  bool systemFrame = true;             // false: the page draws its title bar, as in the main window
  // Like the start of the main window: registerWidgets(), routes, loadShell(),
  // first page.
  std::function<void(Runtime&)> build;
  std::function<void()> closed; // it is gone, and its Runtime too
};

class Runtime final : private WindowClient {
public:
  static std::unique_ptr<Runtime> create(const RuntimeOptions& options, std::string& error);
  ~Runtime() override;

  // --- windows ---------------------------------------------------------------

  // Opens a window with its own document, router, shortcuts, menus and dialogs.
  // Style sheets and the theme are those of the app. The result is valid until
  // `closed`; null if it failed. Not from inside a View's constructor.
  Runtime* openWindow(WindowSetup setup, std::string& error);
  // After the current event. Closing the main window ends the app.
  void closeWindow();
  Runtime& mainWindow() { return *main_; }
  bool isMainWindow() const { return main_ == this; }
  // The window whose event handler, task, timer or frame is running. What a
  // task or timer does belongs to the window that started it.
  static Runtime& current();
  // Makes a window the current one for a while, for code that reaches into
  // another window than its own.
  struct Shared;
  class Scope {
  public:
    explicit Scope(Runtime& window);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

  private:
    Shared& shared_;
    Runtime* before_;
  };

  // --- setup -----------------------------------------------------------------

  // Style sheets apply in the order they are added, the theme comes last. Both
  // are for all windows.
  void addStyle(const std::string& path);
  // The document around all pages. `ready` runs now and again after every
  // reload; attach listeners to shell elements there.
  bool loadShell(const std::string& path, std::function<void(Rml::ElementDocument&)> ready = {});
  // Runs whenever a shell document was loaded, before `ready` and the pages.
  void onShell(std::function<void(Rml::ElementDocument&)> handler) { shellHooks_.push_back(std::move(handler)); }
  void setTheme(Theme theme);

  // Keeps an object until RmlUi shuts down.
  void own(std::shared_ptr<void> object) { owned_.push_back(std::move(object)); }

  Router& router() { return router_; }
  Shortcuts& shortcuts() { return shortcuts_; }
  Files& files();
  Rml::Context& context() { return *context_; }
  Rml::ElementDocument* document() { return document_; }
  Renderer& renderer() { return *renderer_; }
  Window* window() { return window_.get(); } // null offscreen
  const RuntimeOptions& options() const { return options_; }
  const nlohmann::json& fixture() const { return options_.fixture; }

  float scale() const { return scale_; } // pixels per dp

  // --- running ---------------------------------------------------------------

  int run();
  void quit(int code = 0);
  // Asked when the user closes the window. Return false to keep it, typically
  // after hiding the window to the tray. Default: closeWindow().
  void onCloseRequest(std::function<bool()> handler) { closeRequest_ = std::move(handler); }

  // runtime::post() for a task that only makes sense while this window exists.
  void later(std::function<void()> task);

  // RmlUi changes made in event handlers, tasks and timers are picked up by
  // themselves. Call this after changing something RmlUi cannot see, such as a
  // VideoSurface.
  void requestFrame() { dirty_ = true; }
  // Runs before every frame, for things that move with the clock. Returning
  // true asks for another frame right after this one.
  using FrameCallback = std::function<bool()>;
  [[nodiscard]] std::shared_ptr<void> onFrame(FrameCallback callback);
  // Runs when the sizes and positions of this frame are known. Returning true
  // means something was changed that needs another layout.
  [[nodiscard]] std::shared_ptr<void> onLayout(FrameCallback callback);
  // Sees every key before shortcuts and the focused element do; the newest
  // filter first. Returning true keeps the key from everything else.
  using KeyFilter = std::function<bool(const Rml::Event&)>;
  [[nodiscard]] std::shared_ptr<void> onKey(KeyFilter filter);
  // The user pressed the part of the window that moves it, or left the window.
  // Menus close on this.
  void onPointerElsewhere(std::function<void()> handler) { pointerElsewhere_ = std::move(handler); }

  // Hides the pointer over the window while a handle lives, for a video in full
  // screen whose controls are hidden. The pointer still moves and clicks.
  [[nodiscard]] std::shared_ptr<void> hideCursor();
  // Keeps the display from turning off while a handle lives, for a video that plays.
  [[nodiscard]] std::shared_ptr<void> keepScreenOn();
  const System& system() const;

  // A window in the tray throws its document away after half a minute, unless a
  // page or one of these answers false. The next frame builds it again.
  void onUnload(std::function<bool()> mayUnload) { unloadQuestions_.push_back(std::move(mayUnload)); }
  bool unload(); // now; false if somebody objected
  bool unloaded() const { return unloaded_; }

  // Lays out and draws until nothing moves, then writes a PNG. Offscreen only.
  bool screenshot(const std::string& path, std::string& error);
  // Steps the simulated clock and draws one frame. Offscreen only.
  void step(double seconds);
  // Another size and scale, as after a move to another monitor. Offscreen only.
  void resize(int width, int height, float scale) { windowResized(width, height, scale); }
  bool readPixels(PixelImage& out) { return renderer_->readPixels(out); }
  int problems() const { return system().problems(); }

private:
  explicit Runtime(const RuntimeOptions& options);
  Runtime(Runtime& main, WindowSetup setup);
  bool start(std::string& error);
  bool startWindow(WindowOptions window, std::string& error);
  bool startContext(std::string& error);
  std::vector<Runtime*> windows();
  void closeOthers();
  void removeClosed();
  void handle(const SDL_Event& event);
  void pumpEvents();
  void turn();
  bool runTasks();
  FrameResult drawFrame(bool force);
  void updateLayout();
  void applySizeClasses();
  bool settleContainers();
  void addRootListeners();
  void applyStyles();
  void clearFileCaches();
  void applyWindowState();
  void reload(bool documents);
  void closeDocument();
  void releaseHiddenResources();
  double waitSeconds();
  template <class F> void dispatch(F&& action);
  void pointerMoved(int x, int y, int modifiers);

  static constexpr double kNever = std::numeric_limits<double>::infinity();

  WindowArea areaAt(int x, int y) override;
  void windowResized(int width, int height, float scale) override;
  void windowStateChanged(const WindowState& state) override;
  void displayChanged() override;
  void modalTick() override;
  void dragAreaPressed() override;
  void framePointerMoved(int x, int y) override;
  void framePointerLeft() override;
  void framePointerButton(bool down) override;

  RuntimeOptions options_;
  std::unique_ptr<Shared> own_; // what all windows use together; main window only
  Shared& shared_;
  Runtime* main_;
  WindowSetup setup_; // other windows only
  int id_ = 0;        // 0: the main window
  // The window goes after the renderer that draws to it.
  std::unique_ptr<Window> window_;
  std::unique_ptr<Renderer> renderer_;
  Rml::Context* context_ = nullptr;
  std::unique_ptr<ScrollBars> scrollBars_;
  Rml::ElementDocument* document_ = nullptr;
  Router router_;
  Shortcuts shortcuts_;
  Listeners rootListeners_, shellListeners_;
  TextInput textInput_;
  std::vector<std::shared_ptr<void>> owned_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);

  std::string shellPath_;
  std::function<void(Rml::ElementDocument&)> shellReady_;
  std::vector<std::function<void(Rml::ElementDocument&)>> shellHooks_;
  bool stylesDirty_ = false;

  std::vector<std::weak_ptr<FrameCallback>> frameCallbacks_, layoutCallbacks_;
  std::vector<std::weak_ptr<KeyFilter>> keyFilters_;
  std::function<void()> pointerElsewhere_;
  bool keyRepeated_ = false;
  std::function<bool()> closeRequest_;
  std::vector<std::function<bool()>> unloadQuestions_;
  int width_ = 1, height_ = 1;
  float scale_ = 1.f;
  bool dirty_ = true;    // something may have changed since the last frame
  bool running_ = false;
  bool closing_ = false; // the window is going away and reports nothing any more
  bool unloaded_ = false;
  int exitCode_ = 0;
  double nextUpdate_ = 0, lastDraw_ = 0, lastPresent_ = 0;
  double releaseAt_ = kNever, unloadAt_ = kNever; // while nobody sees the window
  bool lastUnchanged_ = false, trimmed_ = false;
  double framePeriod_ = 1.0 / 60;
};

} // namespace shard::ui

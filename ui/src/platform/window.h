// The application window. The page draws its own title bar, so the window asks
// the page what is under the pointer and otherwise behaves like any other
// window of the system: shadow, rounded corners, snapping, resize borders.
#pragma once

#include <RmlUi/Core/Types.h>

#include <cstdint>
#include <memory>
#include <string>

struct SDL_Window;

namespace shard::ui {

enum class WindowArea : uint8_t {
  Client,         // the page handles the pointer
  Drag,           // moves the window; double-click maximises
  MaximizeButton, // the page draws it, Windows shows its snap layouts for it
};

struct WindowState {
  bool visible = false; // shown and not minimised
  bool minimized = false; // still in the task bar, unlike a window in the tray
  bool active = false;  // has keyboard focus
  bool maximized = false;
  bool fullscreen = false;
  bool operator==(const WindowState&) const = default;
};

// Everything the window needs from the runtime. Called on the UI thread, also
// from inside the system's own loop while the user drags a window edge.
class WindowClient {
public:
  virtual ~WindowClient() = default;

  virtual WindowArea areaAt(int x, int y) = 0; // pixels
  // Lay out, draw and present at the new size before returning: the frame
  // appears together with the window edge.
  virtual void windowResized(int width, int height, float scale) = 0;
  virtual void windowStateChanged(const WindowState& state) = 0;
  virtual void displayChanged() = 0;
  // Keeps animations, timers and posted tasks alive in the system's own loops.
  virtual void modalTick() = 0;
  // The press that starts a window move. Menus close on it.
  virtual void dragAreaPressed() = 0;
  // Pointer over the maximise button, which the system treats as window frame.
  virtual void framePointerMoved(int x, int y) = 0;
  virtual void framePointerLeft() = 0;
  virtual void framePointerButton(bool down) = 0;
};

struct WindowOptions {
  std::string title;
  int width = 1280, height = 800;      // dp, for the first start
  int minWidth = 480, minHeight = 360; // dp; tiling window managers may ignore it
  Rml::Colourb background = {16, 16, 18, 255};
  bool opengl = false;      // what will draw to it; has to be known from the start
  bool systemFrame = false; // the system's title bar above the page; always so on Linux
  // Remembers position, size and maximised state. Empty: do not.
  std::string placementFile;
};

class Window {
public:
  static void prepare(); // before SDL starts
  static std::unique_ptr<Window> create(const WindowOptions& options, WindowClient& client, std::string& error);
  virtual ~Window() = default;

  virtual SDL_Window* sdl() const = 0;
  // For the file dialogs of the system: HWND, or SDL_Window* on Linux.
  virtual void* renderTarget() const = 0;
  virtual int width() const = 0; // pixels
  virtual int height() const = 0;
  virtual float scale() const = 0; // pixels per dp
  virtual const WindowState& state() const = 0;
  // True if the page must not draw buttons to close and maximise the window.
  virtual bool systemFrame() const = 0;

  // Calls windowResized() while the window is still invisible, so it never
  // appears empty.
  virtual void show(bool activate) = 0;
  virtual void hide() = 0;
  virtual void minimize() = 0;
  virtual void toggleMaximize() = 0;
  virtual void setFullscreen(bool on) = 0;
  // On while a text field has the focus. Otherwise an input method would keep
  // the keys of shortcuts for itself. Switching it off ends a composition.
  virtual void setTextInput(bool on) = 0;
  // The colour of a fresh window edge before the next frame is there.
  virtual void setBackground(Rml::Colourb color) = 0;
  virtual void savePlacement() = 0;
  // After each batch of events: tells the client what they changed, where the
  // window did not already do so by itself.
  virtual void update() = 0;
};

} // namespace shard::ui

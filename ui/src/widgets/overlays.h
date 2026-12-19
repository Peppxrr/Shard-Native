// What floats above the pages: popovers, menus, dialogs, toasts and tooltips.
// This is the layer itself: stacking, placement, focus and keys. Pages use
// menu.h, dialog.h and toast.h.
#pragma once

#include "runtime/element_ref.h"
#include "runtime/runtime.h"
#include "widgets/place.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace shard::ui {

using LayerId = unsigned; // 0: none

struct PopoverOptions {
  Rml::Element* anchor = nullptr; // what it belongs to; closes when that goes away
  // Where to put it, in window pixels. Without one it goes next to the anchor.
  std::optional<Rml::Vector2f> point;
  Side side = Side::Below;
  Align align = Align::Start;
  float gap = 4;           // dp
  bool matchWidth = false; // at least as wide as the anchor
  float maxHeight = 0;     // dp; it scrolls beyond this. 0: as high as the window allows
  std::string component;   // data-shard-component
  std::string classes;
  std::function<void()> closed;
};

class Overlays {
public:
  explicit Overlays(Runtime& runtime);
  ~Overlays();
  // Those of the current window.
  static Overlays& get();

  Runtime& runtime() { return runtime_; }

  // Opening a popover for an anchor that already has one closes that one and
  // returns 0, so a button can simply open it on every click.
  LayerId openPopover(PopoverOptions options, std::unique_ptr<View> view);

  // Closing takes effect at once for the user; the elements and the view go
  // away after the current event, so their own handlers may close them.
  void close(LayerId id);
  bool isOpen(LayerId id) const;
  void closePopovers();
  bool dialogOpen() const;

  // Whether the last input came from the keyboard: then the focus is shown.
  bool keyboardInUse() const { return keyboard_; }

  // --- for menu.cpp, dialog.cpp, toast.cpp ----------------------------------
  struct Layer {
    LayerId id = 0;
    bool dialog = false;
    Rml::Element* root = nullptr;  // removed with the layer
    Rml::Element* panel = nullptr; // the visible box
    std::unique_ptr<View> view;
    PopoverOptions popover;
    ElementRef anchor, owner, returnFocus;
    // Sees every key while this is the top layer; true keeps it.
    std::function<bool(const Rml::Event&)> key;
    std::function<void()> closed;
    bool fresh = true; // not laid out yet
    std::function<void()> placed; // once, when it has its place and its final height
  };
  Layer& push(std::unique_ptr<Layer> layer);
  Layer* top() { return layers_.empty() ? nullptr : layers_.back().get(); }
  // Fills the window, lets the mouse through. Null before the shell is loaded.
  Rml::Element* host() { return host_; }
  Rml::Element* focused() const;

private:
  void attach(Rml::ElementDocument& document);
  bool layout();
  bool key(const Rml::Event& event);
  void pressed(const Rml::Event& event);
  bool place(Layer& layer);
  void focusFirst(Layer& layer);
  bool moveFocus(Rml::Element* within, bool forward);
  void remove(size_t index);
  void flush();

  Runtime& runtime_;
  Listeners listeners_;
  Rml::Element* host_ = nullptr;
  std::vector<std::unique_ptr<Layer>> layers_, closing_;
  std::vector<std::shared_ptr<void>> hooks_;
  bool keyboard_ = false;
};

// Elements inside `root` that Tab stops at, in order.
std::vector<Rml::Element*> tabStops(Rml::Element* root);

} // namespace shard::ui

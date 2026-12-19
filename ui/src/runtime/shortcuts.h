// Keyboard shortcuts of pages and dialogs.
//
// A shortcut works while the element it belongs to is on screen and no dialog
// covers it. Text fields win: while one has the focus, only shortcuts that mean
// nothing to it (Ctrl+S, F2, Esc) get through. Inside a View use
// View::shortcut(), which ends with the view.
#pragma once

#include "runtime/element_ref.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/Input.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui {

struct ShortcutOptions {
  bool repeat = false;      // also while the key is held down
  bool whileTyping = false; // even if a text field would use the key
};

// An element that uses some keys itself while it has the focus, such as the
// arrow keys of a slider. Shortcuts leave those alone.
class KeyConsumer {
public:
  virtual bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const = 0;
  // Whether Enter and Space press it like a button while the focus ring shows.
  virtual bool pressable() const { return true; }

protected:
  ~KeyConsumer() = default;
};

struct KeyChord {
  Rml::Input::KeyIdentifier key = Rml::Input::KI_UNKNOWN;
  int modifiers = 0; // Rml::Input::KM_CTRL, KM_SHIFT, KM_ALT, KM_META
  bool operator==(const KeyChord&) const = default;
};

// "Ctrl+Shift+S", "Space", "F2", "Del", "Left", "Ctrl++". Key is KI_UNKNOWN if
// the text means nothing.
KeyChord parseChord(const std::string& text);
// The parts to show as key caps: {"Ctrl", "Shift", "S"}.
std::vector<std::string> chordParts(const std::string& text);

// The control that has the focus, also when the focus is on one of its parts
// (marked with data-inner).
const KeyConsumer* focusedControl(Rml::Element* focus);

// The key and modifiers of a keydown event.
KeyChord chordOf(const Rml::Event& event);
bool isTextField(const Rml::Element* element);

class Shortcuts {
public:
  using Handler = std::function<void()>;

  // `scope` is the element the shortcut belongs to, null for the whole app.
  // It ends when the returned handle is destroyed. If two match, the newer wins.
  [[nodiscard]] std::shared_ptr<void> add(const std::string& keys, Rml::Element* scope, Handler handler, ShortcutOptions options = {});

  // Only shortcuts that belong to something inside this element work. Set while
  // a dialog is open, null afterwards.
  void setBoundary(Rml::Element* element) { boundary_ = element; }

  // Called by the runtime for every key, before the focused element sees it.
  bool handle(const Rml::Event& keydown, bool repeated);

private:
  struct Entry {
    KeyChord chord;
    ElementRef scope;
    Handler handler;
    ShortcutOptions options;
  };

  std::vector<std::weak_ptr<Entry>> entries_;
  ElementRef boundary_;
};

} // namespace shard::ui

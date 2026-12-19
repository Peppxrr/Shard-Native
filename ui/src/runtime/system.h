// RmlUi's view of the operating system: clock, clipboard, cursor, text input,
// and translation of SDL input.
#pragma once

#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/SystemInterface.h>
#include <RmlUi/Core/TextInputHandler.h>

#include <SDL3/SDL.h>

#include <functional>
#include <memory>
#include <string>

namespace shard::ui {

class Window;

// The field an input method writes to, and where its unfinished text is, in
// characters. Each window has its own.
struct TextInput {
  Rml::TextInputContext* field = nullptr;
  int start = 0, end = 0;
};

class System final : public Rml::SystemInterface, public Rml::TextInputHandler {
public:
  ~System() override;

  void setWindow(Window* window, TextInput* text)
  {
    window_ = window;
    text_ = text;
  }
  // Offscreen rendering steps the clock itself.
  void useManualClock() { manual_ = true; }
  void advance(double seconds) { manualTime_ += seconds; }
  // Warnings and errors RmlUi reported since the start.
  int problems() const { return problems_; }
  // Behind the functions of the same name in Runtime.
  std::shared_ptr<void> hideCursor();
  std::shared_ptr<void> keepScreenOn();
  bool cursorHidden() const { return !hiddenCursor_.expired(); }
  bool screenKeptOn() const { return !screenOn_.expired(); }

  double GetElapsedTime() override;
  bool LogMessage(Rml::Log::Type type, const Rml::String& message) override;
  void SetMouseCursor(const Rml::String& name) override;
  void SetClipboardText(const Rml::String& text) override;
  void GetClipboardText(Rml::String& text) override;
  void ActivateKeyboard(Rml::Vector2f caret, float lineHeight) override;
  void DeactivateKeyboard() override;

  // Input methods: text that is still being composed stands in the field,
  // underlined.
  void OnActivate(Rml::TextInputContext* input) override
  {
    if (text_)
      *text_ = {input};
  }
  void OnDeactivate(Rml::TextInputContext* input) override;
  void OnDestroy(Rml::TextInputContext* input) override { forget(input); }
  void editText(const SDL_TextEditingEvent& event);
  // Keeps the text as it is. The user went on with something else.
  void finishComposition();

private:
  void forget(Rml::TextInputContext* input)
  {
    if (text_ && text_->field == input)
      *text_ = {};
  }

  Window* window_ = nullptr;
  TextInput* text_ = nullptr;
  bool keepCandidates_ = false;
  SDL_Cursor* cursors_[SDL_SYSTEM_CURSOR_COUNT] = {};
  std::weak_ptr<void> hiddenCursor_, screenOn_;
  std::string clipboard_; // used without a window
  bool manual_ = false;
  double manualTime_ = 0;
  int problems_ = 0;
};

Rml::Input::KeyIdentifier toRmlKey(SDL_Keycode key);
int toRmlModifiers(SDL_Keymod modifiers);

} // namespace shard::ui

// The key table and the composition logic come from RmlUi's SDL platform
// backend (MIT, Copyright (c) 2019-2025 The RmlUi Team and contributors).
#include "runtime/system.h"

#include "platform/window.h"

#include <RmlUi/Core/Log.h>
#include <RmlUi/Core/StringUtilities.h>
#include <RmlUi/Core/TextInputContext.h>

#include <cstdio>

namespace shard::ui {

namespace {

// One switch for everybody who asks: on with the first handle, off with the last.
std::shared_ptr<void> shared(std::weak_ptr<void>& current, bool window, bool (*on)(), bool (*off)())
{
  std::shared_ptr<void> handle = current.lock();
  if (!handle) {
    if (window)
      on();
    handle = std::shared_ptr<void>(&current, [window, off](void*) {
      if (window)
        off();
    });
    current = handle;
  }
  return handle;
}

} // namespace

System::~System()
{
  for (SDL_Cursor* cursor : cursors_)
    if (cursor)
      SDL_DestroyCursor(cursor);
}

double System::GetElapsedTime()
{
  if (manual_)
    return manualTime_;
  static const Uint64 start = SDL_GetPerformanceCounter();
  return static_cast<double>(SDL_GetPerformanceCounter() - start) / static_cast<double>(SDL_GetPerformanceFrequency());
}

bool System::LogMessage(Rml::Log::Type type, const Rml::String& message)
{
  const bool problem = type == Rml::Log::LT_ERROR || type == Rml::Log::LT_ASSERT || type == Rml::Log::LT_WARNING;
  if (problem) {
    ++problems_;
    std::fprintf(stderr, "[ui] %s: %s\n", type == Rml::Log::LT_WARNING ? "warning" : "error", message.c_str());
  }
  return true;
}

void System::SetMouseCursor(const Rml::String& name)
{
  if (!window_)
    return;
  static constexpr struct {
    const char* name;
    SDL_SystemCursor cursor;
  } kCursors[] = {
      {"pointer", SDL_SYSTEM_CURSOR_POINTER},     {"text", SDL_SYSTEM_CURSOR_TEXT},
      {"move", SDL_SYSTEM_CURSOR_MOVE},           {"grab", SDL_SYSTEM_CURSOR_MOVE},
      {"cross", SDL_SYSTEM_CURSOR_CROSSHAIR},     {"unavailable", SDL_SYSTEM_CURSOR_NOT_ALLOWED},
      {"wait", SDL_SYSTEM_CURSOR_WAIT},           {"resize", SDL_SYSTEM_CURSOR_NWSE_RESIZE},
      {"ew-resize", SDL_SYSTEM_CURSOR_EW_RESIZE}, {"ns-resize", SDL_SYSTEM_CURSOR_NS_RESIZE},
  };
  SDL_SystemCursor wanted = name.compare(0, 12, "rmlui-scroll") == 0 ? SDL_SYSTEM_CURSOR_MOVE : SDL_SYSTEM_CURSOR_DEFAULT;
  for (const auto& entry : kCursors)
    if (name == entry.name)
      wanted = entry.cursor;
  SDL_Cursor*& cursor = cursors_[wanted];
  if (!cursor)
    cursor = SDL_CreateSystemCursor(wanted);
  if (cursor)
    SDL_SetCursor(cursor);
}

std::shared_ptr<void> System::hideCursor() { return shared(hiddenCursor_, window_ != nullptr, SDL_HideCursor, SDL_ShowCursor); }

std::shared_ptr<void> System::keepScreenOn()
{
  return shared(screenOn_, window_ != nullptr, SDL_DisableScreenSaver, SDL_EnableScreenSaver);
}

void System::SetClipboardText(const Rml::String& text)
{
  if (window_)
    SDL_SetClipboardText(text.c_str());
  else
    clipboard_ = text;
}

void System::GetClipboardText(Rml::String& text)
{
  if (!window_) {
    text = clipboard_;
    return;
  }
  char* raw = SDL_GetClipboardText();
  text = raw ? raw : "";
  SDL_free(raw);
}

void System::ActivateKeyboard(Rml::Vector2f caret, float lineHeight)
{
  if (!window_)
    return;
  window_->setTextInput(true);
  if (keepCandidates_)
    return;
  // Where an input method shows its list.
  const float density = SDL_GetWindowPixelDensity(window_->sdl());
  const SDL_Rect area = {static_cast<int>(caret.x / density), static_cast<int>(caret.y / density), 1,
                         static_cast<int>(lineHeight / density)};
  SDL_SetTextInputArea(window_->sdl(), &area, 0);
}

void System::DeactivateKeyboard()
{
  if (window_)
    window_->setTextInput(false);
}

void System::OnDeactivate(Rml::TextInputContext* input)
{
  if (text_ && text_->field == input && text_->start != text_->end)
    input->SetCompositionRange(0, 0);
  forget(input);
}

void System::editText(const SDL_TextEditingEvent& event)
{
  if (!text_ || !text_->field)
    return;
  auto& [field, start, end] = *text_;
  const Rml::String text = event.text;
  const int length = static_cast<int>(Rml::StringUtilities::LengthUTF8(text));
  if (start == end) {
    if (length == 0)
      return; // the end of a composition that was finished here already
    field->GetSelectionRange(start, end);
  }
  // A commit arrives as an empty edit followed by ordinary text input.
  field->SetText(text, start, end);
  end = start + length;
  field->SetCompositionRange(start, end);
  const bool caret = event.start >= 0 && event.length >= 0;
  // The list stands below the part being converted, not below the caret, or it
  // would move with every letter.
  field->SetCursorPosition(caret && event.length > 0 ? start + event.start : start);
  keepCandidates_ = length > 0;
  if (caret)
    field->SetSelectionRange(start + event.start, start + event.start + event.length);
  else
    field->SetCursorPosition(end);
  keepCandidates_ = false;
}

void System::finishComposition()
{
  if (!text_ || text_->start == text_->end)
    return;
  text_->start = text_->end = 0;
  if (text_->field)
    text_->field->SetCompositionRange(0, 0);
  if (window_) {
    window_->setTextInput(false);
    window_->setTextInput(true);
  }
}

int toRmlModifiers(SDL_Keymod modifiers)
{
  int out = 0;
  if (modifiers & SDL_KMOD_CTRL)
    out |= Rml::Input::KM_CTRL;
  if (modifiers & SDL_KMOD_SHIFT)
    out |= Rml::Input::KM_SHIFT;
  if (modifiers & SDL_KMOD_ALT)
    out |= Rml::Input::KM_ALT;
  if (modifiers & SDL_KMOD_GUI)
    out |= Rml::Input::KM_META;
  if (modifiers & SDL_KMOD_NUM)
    out |= Rml::Input::KM_NUMLOCK;
  if (modifiers & SDL_KMOD_CAPS)
    out |= Rml::Input::KM_CAPSLOCK;
  return out;
}

Rml::Input::KeyIdentifier toRmlKey(SDL_Keycode key)
{
  switch (key) {
  case SDLK_UNKNOWN: return Rml::Input::KI_UNKNOWN;
  case SDLK_ESCAPE: return Rml::Input::KI_ESCAPE;
  case SDLK_SPACE: return Rml::Input::KI_SPACE;
  case SDLK_0: return Rml::Input::KI_0;
  case SDLK_1: return Rml::Input::KI_1;
  case SDLK_2: return Rml::Input::KI_2;
  case SDLK_3: return Rml::Input::KI_3;
  case SDLK_4: return Rml::Input::KI_4;
  case SDLK_5: return Rml::Input::KI_5;
  case SDLK_6: return Rml::Input::KI_6;
  case SDLK_7: return Rml::Input::KI_7;
  case SDLK_8: return Rml::Input::KI_8;
  case SDLK_9: return Rml::Input::KI_9;
  case SDLK_A: return Rml::Input::KI_A;
  case SDLK_B: return Rml::Input::KI_B;
  case SDLK_C: return Rml::Input::KI_C;
  case SDLK_D: return Rml::Input::KI_D;
  case SDLK_E: return Rml::Input::KI_E;
  case SDLK_F: return Rml::Input::KI_F;
  case SDLK_G: return Rml::Input::KI_G;
  case SDLK_H: return Rml::Input::KI_H;
  case SDLK_I: return Rml::Input::KI_I;
  case SDLK_J: return Rml::Input::KI_J;
  case SDLK_K: return Rml::Input::KI_K;
  case SDLK_L: return Rml::Input::KI_L;
  case SDLK_M: return Rml::Input::KI_M;
  case SDLK_N: return Rml::Input::KI_N;
  case SDLK_O: return Rml::Input::KI_O;
  case SDLK_P: return Rml::Input::KI_P;
  case SDLK_Q: return Rml::Input::KI_Q;
  case SDLK_R: return Rml::Input::KI_R;
  case SDLK_S: return Rml::Input::KI_S;
  case SDLK_T: return Rml::Input::KI_T;
  case SDLK_U: return Rml::Input::KI_U;
  case SDLK_V: return Rml::Input::KI_V;
  case SDLK_W: return Rml::Input::KI_W;
  case SDLK_X: return Rml::Input::KI_X;
  case SDLK_Y: return Rml::Input::KI_Y;
  case SDLK_Z: return Rml::Input::KI_Z;
  case SDLK_SEMICOLON: return Rml::Input::KI_OEM_1;
  case SDLK_PLUS: return Rml::Input::KI_OEM_PLUS;
  case SDLK_COMMA: return Rml::Input::KI_OEM_COMMA;
  case SDLK_MINUS: return Rml::Input::KI_OEM_MINUS;
  case SDLK_PERIOD: return Rml::Input::KI_OEM_PERIOD;
  case SDLK_SLASH: return Rml::Input::KI_OEM_2;
  case SDLK_GRAVE: return Rml::Input::KI_OEM_3;
  case SDLK_LEFTBRACKET: return Rml::Input::KI_OEM_4;
  case SDLK_BACKSLASH: return Rml::Input::KI_OEM_5;
  case SDLK_RIGHTBRACKET: return Rml::Input::KI_OEM_6;
  case SDLK_DBLAPOSTROPHE: return Rml::Input::KI_OEM_7;
  case SDLK_KP_0: return Rml::Input::KI_NUMPAD0;
  case SDLK_KP_1: return Rml::Input::KI_NUMPAD1;
  case SDLK_KP_2: return Rml::Input::KI_NUMPAD2;
  case SDLK_KP_3: return Rml::Input::KI_NUMPAD3;
  case SDLK_KP_4: return Rml::Input::KI_NUMPAD4;
  case SDLK_KP_5: return Rml::Input::KI_NUMPAD5;
  case SDLK_KP_6: return Rml::Input::KI_NUMPAD6;
  case SDLK_KP_7: return Rml::Input::KI_NUMPAD7;
  case SDLK_KP_8: return Rml::Input::KI_NUMPAD8;
  case SDLK_KP_9: return Rml::Input::KI_NUMPAD9;
  case SDLK_KP_ENTER: return Rml::Input::KI_NUMPADENTER;
  case SDLK_KP_MULTIPLY: return Rml::Input::KI_MULTIPLY;
  case SDLK_KP_PLUS: return Rml::Input::KI_ADD;
  case SDLK_KP_MINUS: return Rml::Input::KI_SUBTRACT;
  case SDLK_KP_PERIOD: return Rml::Input::KI_DECIMAL;
  case SDLK_KP_DIVIDE: return Rml::Input::KI_DIVIDE;
  case SDLK_KP_EQUALS: return Rml::Input::KI_OEM_NEC_EQUAL;
  case SDLK_BACKSPACE: return Rml::Input::KI_BACK;
  case SDLK_TAB: return Rml::Input::KI_TAB;
  case SDLK_CLEAR: return Rml::Input::KI_CLEAR;
  case SDLK_RETURN: return Rml::Input::KI_RETURN;
  case SDLK_PAUSE: return Rml::Input::KI_PAUSE;
  case SDLK_CAPSLOCK: return Rml::Input::KI_CAPITAL;
  case SDLK_PAGEUP: return Rml::Input::KI_PRIOR;
  case SDLK_PAGEDOWN: return Rml::Input::KI_NEXT;
  case SDLK_END: return Rml::Input::KI_END;
  case SDLK_HOME: return Rml::Input::KI_HOME;
  case SDLK_LEFT: return Rml::Input::KI_LEFT;
  case SDLK_UP: return Rml::Input::KI_UP;
  case SDLK_RIGHT: return Rml::Input::KI_RIGHT;
  case SDLK_DOWN: return Rml::Input::KI_DOWN;
  case SDLK_INSERT: return Rml::Input::KI_INSERT;
  case SDLK_DELETE: return Rml::Input::KI_DELETE;
  case SDLK_HELP: return Rml::Input::KI_HELP;
  case SDLK_F1: return Rml::Input::KI_F1;
  case SDLK_F2: return Rml::Input::KI_F2;
  case SDLK_F3: return Rml::Input::KI_F3;
  case SDLK_F4: return Rml::Input::KI_F4;
  case SDLK_F5: return Rml::Input::KI_F5;
  case SDLK_F6: return Rml::Input::KI_F6;
  case SDLK_F7: return Rml::Input::KI_F7;
  case SDLK_F8: return Rml::Input::KI_F8;
  case SDLK_F9: return Rml::Input::KI_F9;
  case SDLK_F10: return Rml::Input::KI_F10;
  case SDLK_F11: return Rml::Input::KI_F11;
  case SDLK_F12: return Rml::Input::KI_F12;
  case SDLK_F13: return Rml::Input::KI_F13;
  case SDLK_F14: return Rml::Input::KI_F14;
  case SDLK_F15: return Rml::Input::KI_F15;
  case SDLK_NUMLOCKCLEAR: return Rml::Input::KI_NUMLOCK;
  case SDLK_SCROLLLOCK: return Rml::Input::KI_SCROLL;
  case SDLK_LSHIFT: return Rml::Input::KI_LSHIFT;
  case SDLK_RSHIFT: return Rml::Input::KI_RSHIFT;
  case SDLK_LCTRL: return Rml::Input::KI_LCONTROL;
  case SDLK_RCTRL: return Rml::Input::KI_RCONTROL;
  case SDLK_LALT: return Rml::Input::KI_LMENU;
  case SDLK_RALT: return Rml::Input::KI_RMENU;
  case SDLK_LGUI: return Rml::Input::KI_LMETA;
  case SDLK_RGUI: return Rml::Input::KI_RMETA;
  default: return Rml::Input::KI_UNKNOWN;
  }
}

} // namespace shard::ui

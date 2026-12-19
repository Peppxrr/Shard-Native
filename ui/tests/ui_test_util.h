// What the UI tests share: input by selector, reading back attributes.
#pragma once

#include "runtime/runtime.h"
#include "test_util.h"

#include <SDL3/SDL_timer.h>

#include <functional>
#include <string>

namespace uitest {

using shard::ui::Runtime;

inline Rml::Element* find(Runtime& ui, const std::string& selector) { return ui.document()->QuerySelector(selector); }

inline Rml::Vector2f centre(Rml::Element* e) { return e->GetAbsoluteOffset(Rml::BoxArea::Border) + e->GetBox().GetSize(Rml::BoxArea::Border) * 0.5f; }

inline void moveTo(Runtime& ui, Rml::Vector2f at)
{
  const Runtime::Scope scope(ui);
  ui.context().ProcessMouseMove(static_cast<int>(at.x), static_cast<int>(at.y), 0);
}

inline void clickAt(Runtime& ui, Rml::Vector2f at, int button = 0)
{
  {
    const Runtime::Scope scope(ui); // as the event loop does it
    moveTo(ui, at);
    ui.context().ProcessMouseButtonDown(button, 0);
    ui.context().ProcessMouseButtonUp(button, 0);
  }
  ui.step(0.02);
}

// Scrolled into the window if it is outside.
inline Rml::Element* reveal(Runtime& ui, const std::string& selector)
{
  Rml::Element* e = find(ui, selector);
  CHECK(e != nullptr);
  if (!e)
    return nullptr;
  const Rml::Vector2f at = centre(e);
  const Rml::Vector2i window = ui.context().GetDimensions();
  if (at.x < 0 || at.y < 0 || at.x >= static_cast<float>(window.x) || at.y >= static_cast<float>(window.y)) {
    e->ScrollIntoView(false);
    ui.step(0.02);
  }
  return e;
}

inline void click(Runtime& ui, const std::string& selector, int button = 0)
{
  if (Rml::Element* e = reveal(ui, selector))
    clickAt(ui, centre(e), button);
}

inline void key(Runtime& ui, Rml::Input::KeyIdentifier key, int modifiers = 0)
{
  {
    const Runtime::Scope scope(ui);
    ui.context().ProcessKeyDown(key, modifiers);
    ui.context().ProcessKeyUp(key, modifiers);
  }
  ui.step(0.02);
}

inline void type(Runtime& ui, const std::string& text)
{
  {
    const Runtime::Scope scope(ui);
    ui.context().ProcessTextInput(text);
  }
  ui.step(0.02);
}

inline std::string text(Runtime& ui, const std::string& selector)
{
  const Rml::Element* e = find(ui, selector);
  return e ? e->GetInnerRML() : "<missing>";
}

inline std::string attribute(Runtime& ui, const std::string& selector, const char* name)
{
  const Rml::Element* e = find(ui, selector);
  return e ? e->GetAttribute<Rml::String>(name, "") : "<missing>";
}

inline int count(Runtime& ui, const std::string& selector)
{
  Rml::ElementList list;
  ui.document()->QuerySelectorAll(list, selector);
  return static_cast<int>(list.size());
}

inline std::string focused(Runtime& ui)
{
  const Rml::Element* e = ui.context().GetFocusElement();
  return !e ? "<none>" : e->GetId().empty() ? e->GetTagName() : e->GetTagName() + "#" + e->GetId();
}

// Real time for the worker threads, simulated time for the app.
inline bool waitFor(Runtime& ui, const std::function<bool()>& done)
{
  // Long enough for a PC that is busy with other tests.
  for (const Uint64 end = SDL_GetTicks() + 15'000; SDL_GetTicks() < end; SDL_Delay(5)) {
    ui.step(0.02);
    if (done())
      return true;
  }
  return false;
}

} // namespace uitest

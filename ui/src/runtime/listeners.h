// Event handlers as functions. They end with their owner, so a page cannot
// receive events after it is gone.
#pragma once

#include "runtime/tasks.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace shard::ui {

using EventHandler = std::function<void(Rml::Event&)>;

class Listeners {
public:
  Listeners() = default;
  Listeners(const Listeners&) = delete;
  Listeners& operator=(const Listeners&) = delete;
  ~Listeners() { clear(); }

  // `capture` sees the event on its way down, before the target does.
  void add(Rml::Element* element, const std::string& event, EventHandler handler, bool capture = false)
  {
    if (!element)
      return;
    auto entry = std::make_shared<Entry>();
    entry->element = element;
    entry->event = event;
    entry->handler = std::move(handler);
    entry->capture = capture;
    element->AddEventListener(event, entry.get(), capture);
    std::erase_if(entries_, [](const auto& e) { return !e->element; });
    entries_.push_back(std::move(entry));
  }

  void clear()
  {
    if (entries_.empty())
      return;
    for (const auto& entry : entries_)
      if (entry->element)
        entry->element->RemoveEventListener(entry->event, entry.get(), entry->capture);
    // One of them may be running right now.
    runtime::post([entries = std::move(entries_)] {});
    entries_.clear();
  }

private:
  struct Entry final : Rml::EventListener {
    Rml::Element* element = nullptr;
    std::string event;
    EventHandler handler;
    bool capture = false;
    void ProcessEvent(Rml::Event& e) override
    {
      // The text field inside a number or search field reports every change of
      // its raw text; only the control around it means something to others.
      if (!element || (e == Rml::EventId::Change && e.GetTargetElement() != element && e.GetTargetElement()->HasAttribute("data-inner")))
        return;
      handler(e);
    }
    void OnDetach(Rml::Element*) override { element = nullptr; }
  };
  std::vector<std::shared_ptr<Entry>> entries_;
};

} // namespace shard::ui

#pragma once

#include <RmlUi/Core/Element.h>

#include <memory>

namespace shard::ui {

// A pointer to an element that becomes null when the element is destroyed.
// Rml::ObserverPtr can be neither copied nor empty outside of the RmlUi DLL.
class ElementRef {
public:
  ElementRef() = default;
  ElementRef(Rml::Element* element)
      : observer_(element ? std::make_shared<Rml::ObserverPtr<Rml::Element>>(element->GetObserverPtr()) : nullptr)
  {
  }
  Rml::Element* get() const { return observer_ ? observer_->get() : nullptr; }
  Rml::Element* operator->() const { return get(); }
  explicit operator bool() const { return get() != nullptr; }
  // Pointed at an element once, even if that is gone by now.
  bool assigned() const { return observer_ != nullptr; }
  void reset() { observer_.reset(); }

private:
  std::shared_ptr<Rml::ObserverPtr<Rml::Element>> observer_;
};

} // namespace shard::ui

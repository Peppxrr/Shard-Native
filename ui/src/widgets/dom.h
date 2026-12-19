// Small helpers for building elements in code.
#pragma once

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/Property.h>

#include <string>
#include <utility>

namespace shard::ui::dom {

inline Rml::ElementPtr create(const std::string& tag, const std::string& classes = {})
{
  Rml::ElementPtr element = Rml::Factory::InstanceElement(nullptr, tag, tag, {});
  if (!classes.empty())
    element->SetClassNames(classes);
  return element;
}

inline Rml::Element* add(Rml::Element* parent, const std::string& tag, const std::string& classes = {})
{
  return parent->AppendChild(create(tag, classes));
}

inline Rml::Element* addSlot(Rml::Element* parent, const std::string& tag, const std::string& slot, const std::string& classes = {})
{
  Rml::ElementPtr element = create(tag, classes);
  element->SetAttribute("data-shard-slot", slot);
  return parent->AppendChild(std::move(element));
}

// Replaces the content by plain text. Cheap when nothing changed.
inline void setText(Rml::Element* element, const std::string& text)
{
  if (element->GetNumChildren() == 1)
    if (auto* node = rmlui_dynamic_cast<Rml::ElementText*>(element->GetFirstChild())) {
      if (node->GetText() != text)
        node->SetText(text);
      return;
    }
  while (element->GetNumChildren() > 0)
    element->RemoveChild(element->GetFirstChild());
  if (text.empty())
    return;
  Rml::ElementPtr node = Rml::Factory::InstanceElement(element, "#text", "#text", {});
  if (auto* textNode = rmlui_dynamic_cast<Rml::ElementText*>(node.get()))
    textNode->SetText(text);
  element->AppendChild(std::move(node));
}

// All text below an element, in order.
inline std::string textOf(const Rml::Element* element)
{
  if (auto* node = rmlui_dynamic_cast<const Rml::ElementText*>(element))
    return node->GetText();
  std::string text;
  for (int i = 0; i < element->GetNumChildren(); ++i)
    text += textOf(element->GetChild(i));
  return text;
}

inline std::string trimmed(std::string text)
{
  const auto space = " \t\r\n";
  text.erase(0, text.find_first_not_of(space));
  text.erase(text.find_last_not_of(space) + 1);
  return text;
}

// Setting an attribute restyles the element, so only do it when it differs.
inline void attribute(Rml::Element* element, const std::string& name, const std::string& value)
{
  const Rml::Variant* current = element->GetAttribute(name);
  if (!current || current->Get<Rml::String>() != value)
    element->SetAttribute(name, value);
}

inline void flag(Rml::Element* element, const std::string& name, bool on)
{
  if (on == element->HasAttribute(name))
    return;
  if (on)
    element->SetAttribute(name, Rml::String());
  else
    element->RemoveAttribute(name);
}

inline bool disabled(const Rml::Element* element)
{
  for (; element; element = const_cast<Rml::Element*>(element)->GetParentNode())
    if (element->HasAttribute("disabled"))
      return true;
  return false;
}

inline bool contains(const Rml::Element* ancestor, const Rml::Element* element)
{
  for (; element; element = const_cast<Rml::Element*>(element)->GetParentNode())
    if (element == ancestor)
      return true;
  return false;
}

// Pixels, setting a property only when it changes.
inline bool setPixels(Rml::Element* element, Rml::PropertyId id, float value)
{
  const Rml::Property* current = element->GetLocalProperty(id);
  if (current && current->unit == Rml::Unit::PX && current->Get<float>() == value)
    return false;
  return element->SetProperty(id, Rml::Property(value, Rml::Unit::PX));
}

struct Rect {
  float x = 0, y = 0, width = 0, height = 0;
  float right() const { return x + width; }
  float bottom() const { return y + height; }
};

// The border box in window pixels.
inline Rect rectOf(Rml::Element* element)
{
  const Rml::Vector2f position = element->GetAbsoluteOffset(Rml::BoxArea::Border);
  const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
  return {position.x, position.y, size.x, size.y};
}

} // namespace shard::ui::dom

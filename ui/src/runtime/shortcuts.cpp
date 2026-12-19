#include "runtime/shortcuts.h"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Log.h>

#include <algorithm>
#include <cctype>
#include <iterator>

namespace shard::ui {

namespace {

using namespace Rml::Input;

constexpr int kRelevantModifiers = KM_CTRL | KM_SHIFT | KM_ALT | KM_META;

struct KeyName {
  const char* name; // as written and shown
  KeyIdentifier key;
};

// The first name of a key is the one that is shown.
constexpr KeyName kNames[] = {
    {"Space", KI_SPACE},   {"Enter", KI_RETURN},    {"Enter", KI_NUMPADENTER}, {"Esc", KI_ESCAPE},   {"Escape", KI_ESCAPE},
    {"Tab", KI_TAB},       {"Backspace", KI_BACK},  {"Del", KI_DELETE},        {"Delete", KI_DELETE}, {"Insert", KI_INSERT},
    {"Home", KI_HOME},     {"End", KI_END},         {"Page Up", KI_PRIOR},     {"PageUp", KI_PRIOR}, {"Page Down", KI_NEXT},
    {"PageDown", KI_NEXT}, {"Left", KI_LEFT},       {"Right", KI_RIGHT},       {"Up", KI_UP},        {"Down", KI_DOWN},
    {"+", KI_OEM_PLUS},    {"=", KI_OEM_PLUS},      {"+", KI_ADD},             {"-", KI_OEM_MINUS},  {"-", KI_SUBTRACT},
    {",", KI_OEM_COMMA},   {".", KI_OEM_PERIOD},    {"/", KI_OEM_2},           {"[", KI_OEM_4},      {"]", KI_OEM_6},
};

struct ModifierName {
  const char* name;
  int modifier;
};

// The spellings of old settings files are understood too.
constexpr ModifierName kModifiers[] = {{"Ctrl", KM_CTRL}, {"Control", KM_CTRL}, {"CommandOrControl", KM_CTRL}, {"CmdOrCtrl", KM_CTRL}, {"Shift", KM_SHIFT},
                                       {"Alt", KM_ALT},   {"Win", KM_META},     {"Super", KM_META},           {"Meta", KM_META}};

bool same(const std::string& a, const std::string& b)
{
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
}

KeyIdentifier keyByName(const std::string& name)
{
  if (name.size() == 1) {
    const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    if (c >= 'A' && c <= 'Z')
      return static_cast<KeyIdentifier>(KI_A + (c - 'A'));
    if (c >= '0' && c <= '9')
      return static_cast<KeyIdentifier>(KI_0 + (c - '0'));
  }
  if (name.size() >= 2 && name.size() <= 3 && (name[0] == 'F' || name[0] == 'f') && std::isdigit(static_cast<unsigned char>(name[1]))) {
    const int number = std::atoi(name.c_str() + 1);
    if (number >= 1 && number <= 24)
      return static_cast<KeyIdentifier>(KI_F1 + (number - 1));
  }
  for (const KeyName& entry : kNames)
    if (same(name, entry.name))
      return entry.key;
  return KI_UNKNOWN;
}

// The numeric keypad counts as the same key.
KeyIdentifier canonical(KeyIdentifier key)
{
  switch (key) {
  case KI_NUMPADENTER: return KI_RETURN;
  case KI_ADD: return KI_OEM_PLUS;
  case KI_SUBTRACT: return KI_OEM_MINUS;
  default: return key >= KI_NUMPAD0 && key <= KI_NUMPAD9 ? static_cast<KeyIdentifier>(KI_0 + (key - KI_NUMPAD0)) : key;
  }
}

std::vector<std::string> split(const std::string& text)
{
  std::vector<std::string> parts(1);
  for (char c : text) {
    // "Ctrl++" ends with the key itself.
    if (c == '+' && !parts.back().empty())
      parts.emplace_back();
    else
      parts.back() += c;
  }
  for (auto& part : parts) {
    part.erase(0, part.find_first_not_of(' '));
    part.erase(part.find_last_not_of(' ') + 1);
  }
  return parts;
}

bool textFieldUses(const KeyChord& chord)
{
  if (chord.key == KI_ESCAPE || (chord.key >= KI_F1 && chord.key <= KI_F24))
    return false;
  // Ctrl+Alt is AltGr on many layouts and types characters.
  if ((chord.modifiers & KM_CTRL) && (chord.modifiers & KM_ALT))
    return true;
  if (!(chord.modifiers & (KM_CTRL | KM_ALT | KM_META)))
    return true;
  switch (chord.key) {
  case KI_A: case KI_C: case KI_V: case KI_X: case KI_Y: case KI_Z:
  case KI_LEFT: case KI_RIGHT: case KI_UP: case KI_DOWN: case KI_HOME: case KI_END:
  case KI_BACK: case KI_DELETE: case KI_INSERT:
    return true;
  default: return false;
  }
}

bool contains(const Rml::Element* ancestor, const Rml::Element* element)
{
  for (; element; element = const_cast<Rml::Element*>(element)->GetParentNode())
    if (element == ancestor)
      return true;
  return false;
}

} // namespace

KeyChord parseChord(const std::string& text)
{
  KeyChord chord;
  for (const std::string& part : split(text)) {
    const auto modifier = std::find_if(std::begin(kModifiers), std::end(kModifiers), [&](const ModifierName& m) { return same(part, m.name); });
    if (modifier != std::end(kModifiers))
      chord.modifiers |= modifier->modifier;
    else if (chord.key != KI_UNKNOWN)
      return {}; // two keys, or a modifier this does not know
    else if ((chord.key = keyByName(part)) == KI_UNKNOWN)
      return {};
  }
  return chord;
}

std::vector<std::string> chordParts(const std::string& text)
{
  std::vector<std::string> parts = split(text);
  std::erase_if(parts, [](const std::string& part) { return part.empty(); });
  for (std::string& part : parts) {
    // "ctrl", "f8" and "s" alike.
    part[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(part[0])));
    const auto shown = [&](const auto& names, auto member, auto wanted) {
      for (const auto& entry : names)
        if (entry.*member == wanted) {
          part = entry.name;
          break;
        }
    };
    const auto modifier = std::find_if(std::begin(kModifiers), std::end(kModifiers), [&](const ModifierName& m) { return same(part, m.name); });
    if (modifier != std::end(kModifiers))
      shown(kModifiers, &ModifierName::modifier, modifier->modifier);
    else if (const KeyIdentifier key = keyByName(part); part.size() > 1 && key != KI_UNKNOWN)
      shown(kNames, &KeyName::key, key);
  }
  return parts;
}

KeyChord chordOf(const Rml::Event& event)
{
  KeyChord chord;
  chord.key = static_cast<KeyIdentifier>(event.GetParameter<int>("key_identifier", KI_UNKNOWN));
  if (event.GetParameter<int>("ctrl_key", 0))
    chord.modifiers |= KM_CTRL;
  if (event.GetParameter<int>("shift_key", 0))
    chord.modifiers |= KM_SHIFT;
  if (event.GetParameter<int>("alt_key", 0))
    chord.modifiers |= KM_ALT;
  if (event.GetParameter<int>("meta_key", 0))
    chord.modifiers |= KM_META;
  return chord;
}

bool isTextField(const Rml::Element* element)
{
  if (!element)
    return false;
  if (element->GetTagName() == "textarea")
    return true;
  if (element->GetTagName() != "input")
    return false;
  const auto type = element->GetAttribute<Rml::String>("type", "text");
  return type == "text" || type == "password";
}

const KeyConsumer* focusedControl(Rml::Element* focus)
{
  for (; focus; focus = focus->GetParentNode()) {
    if (const auto* control = dynamic_cast<const KeyConsumer*>(focus))
      return control;
    if (!focus->HasAttribute("data-inner"))
      break;
  }
  return nullptr;
}

std::shared_ptr<void> Shortcuts::add(const std::string& keys, Rml::Element* scope, Handler handler, ShortcutOptions options)
{
  auto entry = std::make_shared<Entry>();
  entry->chord = parseChord(keys);
  if (entry->chord.key == KI_UNKNOWN)
    Rml::Log::Message(Rml::Log::LT_WARNING, "Unknown shortcut '%s'", keys.c_str());
  entry->chord.key = canonical(entry->chord.key);
  entry->scope = scope;
  entry->handler = std::move(handler);
  entry->options = options;
  std::erase_if(entries_, [](const auto& e) { return e.expired(); });
  entries_.push_back(entry);
  return entry;
}

bool Shortcuts::handle(const Rml::Event& event, bool repeated)
{
  KeyChord chord = chordOf(event);
  if (chord.key == KI_UNKNOWN)
    return false;

  Rml::Element* target = event.GetTargetElement();
  Rml::Element* focus = target && target->GetContext() ? target->GetContext()->GetFocusElement() : nullptr;
  const bool typing = isTextField(focus) && textFieldUses(chord);
  const KeyConsumer* control = focusedControl(focus);
  if (control && control->wantsKey(chord.key, chord.modifiers))
    return false;
  if (focus && !typing && !(control && !control->pressable())) {
    // Enter and Space press the focused button, but only if the focus ring
    // shows which one that is. After a click with the mouse they are free.
    if ((chord.key == KI_RETURN || chord.key == KI_NUMPADENTER || chord.key == KI_SPACE) && !chord.modifiers && focus->IsPseudoClassSet("focus-visible") &&
        focus->GetComputedValues().tab_index() == Rml::Style::TabIndex::Auto)
      return false;
  }

  chord.key = canonical(chord.key);
  for (size_t i = entries_.size(); i-- > 0;) {
    const auto entry = i < entries_.size() ? entries_[i].lock() : nullptr;
    if (!entry || entry->chord != chord || (typing && !entry->options.whileTyping))
      continue;
    const Rml::Element* scope = entry->scope.get();
    if (entry->scope.assigned() && (!scope || !scope->IsVisible(true)))
      continue;
    if (boundary_ && !(scope && contains(boundary_.get(), scope)))
      continue;
    if (!repeated || entry->options.repeat)
      entry->handler();
    return true;
  }
  return false;
}

} // namespace shard::ui

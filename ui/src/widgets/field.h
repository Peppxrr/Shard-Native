// Text fields that know what they hold:
//
//   <shard-number data-value="memory" min="128" max="16384" step="128" suffix="MB"/>
//   <shard-duration data-value="seconds" min="5" max="3600"/>   30s, 5m, 1h 30m, 1:30
//   <shard-search data-value="query" placeholder="Search clips"/>
//
// Plain text is an ordinary <input type="text"/>.
//
// Valid input takes effect while typing. Once the field is left with something
// that makes no sense, it has data-shard-state="invalid" and says why below
// itself; the value stays what it was. Escape brings the old text back.
// A `validity` event with `valid` says when that state changes.
//
// The inner text field sends its own raw `change` events, which on() of a view
// leaves out but data-event-change does not. Use data-value or on().
#pragma once

#include "runtime/listeners.h"
#include "widgets/control.h"

#include <RmlUi/Core/Elements/ElementFormControlInput.h>

#include <optional>

namespace shard::ui {

class FieldElement : public Control {
public:
  bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const override;
  bool valid() const { return problem_.empty(); }
  // Takes over what was typed, as if the field had been left.
  bool finish();
  void focusInput(bool visible);

protected:
  explicit FieldElement(const Rml::String& tag) : Control(tag) {}

  // Text to value, or a sentence about what is wrong with it.
  virtual std::optional<std::string> parse(const std::string& text, std::string& problem) const = 0;
  virtual std::string display(const std::string& value) const { return value; }
  virtual bool stepBy(int) { return false; }

  void build() override;
  void sync() override;
  void ProcessDefaultAction(Rml::Event& event) override;

  std::string typed() const { return input_ ? input_->GetValue() : std::string(); }
  void revert();

  Rml::Element* box_ = nullptr;
  Rml::ElementFormControlInput* input_ = nullptr;

private:
  bool dirty() const { return input_ && typed() != display(valueOf(this)); }
  void setProblem(const std::string& problem);

  Rml::Element *suffix_ = nullptr, *error_ = nullptr;
  Listeners listeners_;
  std::string shown_;   // the value the text was made from
  std::string problem_; // empty: valid
  bool filled_ = false, filling_ = false;
};

class NumberElement final : public FieldElement {
public:
  explicit NumberElement(const Rml::String& tag) : FieldElement(tag) {}

protected:
  std::optional<std::string> parse(const std::string& text, std::string& problem) const override;
  std::string display(const std::string& value) const override;
  bool stepBy(int steps) override;
};

// The value is in seconds.
class DurationElement final : public FieldElement {
public:
  explicit DurationElement(const Rml::String& tag);

protected:
  std::optional<std::string> parse(const std::string& text, std::string& problem) const override;
  std::string display(const std::string& value) const override;
  void sync() override;
};

class SearchElement final : public FieldElement {
public:
  explicit SearchElement(const Rml::String& tag) : FieldElement(tag) {}
  bool wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const override; // Esc clears it first

protected:
  std::optional<std::string> parse(const std::string& text, std::string&) const override { return text; }
  void build() override;
  void sync() override;
  void ProcessDefaultAction(Rml::Event& event) override;

private:
  Rml::Element* clear_ = nullptr;
  Listeners keys_;
};

// Call before saving a form: takes over what is being typed, and returns false
// and moves the focus to the first field that holds nonsense.
bool finishFields(Rml::Element* root);

} // namespace shard::ui

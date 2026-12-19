#include "widgets/field.h"

#include "shard/util/duration.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace shard::ui {

std::string numberText(double value, int decimals)
{
  char buffer[64];
  std::snprintf(buffer, sizeof buffer, "%.*f", decimals, value);
  std::string text = buffer;
  if (text.find('.') != std::string::npos) {
    text.erase(text.find_last_not_of('0') + 1);
    if (text.back() == '.')
      text.pop_back();
  }
  return text == "-0" ? "0" : text;
}

// --- the common part ---------------------------------------------------------

void FieldElement::build()
{
  box_ = dom::add(this, "div", "field__box");
  box_->SetAttribute("data-inner", "");
  Rml::Element* input = dom::add(box_, "input", "field__input");
  input->SetAttribute("type", "text");
  input->SetAttribute("data-inner", "");
  input_ = rmlui_dynamic_cast<Rml::ElementFormControlInput*>(input);
  suffix_ = dom::add(box_, "span", "field__suffix");
  error_ = dom::add(this, "div", "field__error");

  listeners_.add(input, "change", [this](Rml::Event&) {
    if (filling_)
      return;
    // Take over what makes sense at once and say nothing about the rest yet:
    // "1" on the way to "128" is not a mistake.
    std::string problem;
    const auto value = parse(typed(), problem);
    if (!value)
      return;
    setProblem({});
    if (*value != valueOf(this)) {
      shown_ = *value;
      change(*value);
    }
  });
  listeners_.add(input, "blur", [this](Rml::Event&) { finish(); });
  listeners_.add(input, "focus", [this](Rml::Event& event) {
    if (event.GetParameter("focus_visible", false))
      input_->Select();
  });
  // On the way down, before the text field uses the key to move its cursor.
  listeners_.add(this, "keydown", [this](Rml::Event& event) {
    using namespace Rml::Input;
    const KeyChord chord = chordOf(event);
    if (chord.modifiers)
      return;
    if ((chord.key == KI_UP && stepBy(1)) || (chord.key == KI_DOWN && stepBy(-1))) {
      event.StopImmediatePropagation();
    } else if (chord.key == KI_ESCAPE && (dirty() || !valid())) {
      revert();
      event.StopImmediatePropagation();
    } else if (chord.key == KI_RETURN || chord.key == KI_NUMPADENTER) {
      if (finish())
        input_->Select();
    }
  }, true);
}

void FieldElement::sync()
{
  if (!IsClassSet("field"))
    SetClass("field", true); // a class attribute replaces all classes
  if (const auto placeholder = GetAttribute<Rml::String>("placeholder", ""); !placeholder.empty())
    dom::attribute(input_, "placeholder", placeholder);
  const std::string value = valueOf(this);
  if (!filled_ || value != shown_) {
    filled_ = true;
    shown_ = value;
    filling_ = true;
    input_->SetValue(display(value));
    filling_ = false;
    setProblem({});
  }
  dom::setText(suffix_, GetAttribute<Rml::String>("suffix", ""));
  dom::flag(input_, "disabled", dom::disabled(this));
  if (const auto label = GetAttribute<Rml::String>("aria-label", ""); !label.empty())
    dom::attribute(input_, "aria-label", label);
}

bool FieldElement::finish()
{
  if (!input_)
    return true;
  std::string problem;
  const auto value = parse(typed(), problem);
  if (!value) {
    setProblem(problem.empty() ? "This does not look right." : problem);
    return false;
  }
  setProblem({});
  if (*value != valueOf(this))
    change(*value);
  shown_ = *value;
  filling_ = true;
  if (typed() != display(*value))
    input_->SetValue(display(*value));
  filling_ = false;
  commit();
  return true;
}

void FieldElement::revert()
{
  filling_ = true;
  input_->SetValue(display(valueOf(this)));
  filling_ = false;
  setProblem({});
}

void FieldElement::setProblem(const std::string& problem)
{
  if (problem == problem_)
    return;
  const bool changed = problem.empty() != problem_.empty();
  problem_ = problem;
  dom::setText(error_, problem);
  if (!changed)
    return;
  if (problem.empty())
    RemoveAttribute("data-shard-state");
  else
    SetAttribute("data-shard-state", "invalid");
  dom::flag(input_, "aria-invalid", !problem.empty());
  Rml::Dictionary parameters;
  parameters["valid"] = problem.empty();
  DispatchEvent("validity", parameters);
}

void FieldElement::focusInput(bool visible)
{
  if (input_)
    input_->Focus(visible);
}

bool FieldElement::wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const
{
  return key == Rml::Input::KI_ESCAPE && !modifiers && (dirty() || !valid());
}

void FieldElement::ProcessDefaultAction(Rml::Event& event)
{
  // The suffix and the padding belong to the field; so does a <label for>.
  if (event == Rml::EventId::Click && event.GetTargetElement() != input_ && enabled())
    focusInput(false);
  Control::ProcessDefaultAction(event);
}

bool finishFields(Rml::Element* root)
{
  if (auto* field = dynamic_cast<FieldElement*>(root)) {
    if (field->finish())
      return true;
    field->ScrollIntoView(Rml::ScrollAlignment::Nearest);
    field->focusInput(true);
    return false;
  }
  for (int i = 0; i < root->GetNumChildren(); ++i)
    if (!finishFields(root->GetChild(i)))
      return false;
  return true;
}

// --- numbers -----------------------------------------------------------------

namespace {

struct Range {
  double least, most;
  explicit Range(const Rml::Element& e)
      : least(e.GetAttribute<double>("min", -std::numeric_limits<double>::infinity())),
        most(e.GetAttribute<double>("max", std::numeric_limits<double>::infinity()))
  {
  }
  bool contains(double value) const { return value >= least && value <= most; }
  template <class F> std::string problem(F&& text) const
  {
    if (std::isfinite(least) && std::isfinite(most))
      return "Enter " + text(least) + " to " + text(most) + ".";
    return std::isfinite(least) ? "Enter " + text(least) + " or more." : "Enter " + text(most) + " or less.";
  }
};

// Digits after the point that the step needs.
int decimalsOf(const Rml::Element& element)
{
  const std::string step = element.GetAttribute<Rml::String>("step", "1");
  const size_t point = step.find('.');
  return point == std::string::npos ? 0 : static_cast<int>(step.size() - point - 1);
}

std::optional<double> toNumber(std::string text)
{
  text = dom::trimmed(std::move(text));
  std::replace(text.begin(), text.end(), ',', '.');
  if (text.empty())
    return std::nullopt;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (*end || !std::isfinite(value) || text.find_first_of("xXeEnN") != std::string::npos)
    return std::nullopt;
  return value;
}

} // namespace

std::optional<std::string> NumberElement::parse(const std::string& text, std::string& problem) const
{
  const Range range(*this);
  // The unit may be typed along.
  std::string clean = dom::trimmed(text);
  const std::string suffix = GetAttribute<Rml::String>("suffix", "");
  if (!suffix.empty() && clean.size() > suffix.size() && clean.ends_with(suffix))
    clean.resize(clean.size() - suffix.size());
  const auto value = toNumber(clean);
  if (value && range.contains(*value))
    return numberText(*value, decimalsOf(*this));
  problem = std::isfinite(range.least) || std::isfinite(range.most) ? range.problem([](double v) { return numberText(v); }) : "Enter a number.";
  return std::nullopt;
}

std::string NumberElement::display(const std::string& value) const
{
  const auto number = toNumber(value);
  return number ? numberText(*number, decimalsOf(*this)) : value;
}

bool NumberElement::stepBy(int steps)
{
  const Range range(*this);
  const double step = GetAttribute<double>("step", 1);
  const auto current = toNumber(typed());
  if (!enabled())
    return false;
  const double next = std::clamp((current ? *current : std::isfinite(range.least) ? range.least : 0) + steps * step, range.least, range.most);
  if (!current || next != *current) {
    change(numberText(next, decimalsOf(*this)));
    sync();
    commit();
  }
  return true;
}

// --- durations ---------------------------------------------------------------

DurationElement::DurationElement(const Rml::String& tag) : FieldElement(tag)
{
  SetAttribute("data-shard-component", "duration-control");
}

std::optional<std::string> DurationElement::parse(const std::string& text, std::string& problem) const
{
  const Range range(*this);
  const auto seconds = util::parseDuration(text);
  if (!seconds) {
    problem = "Enter a length such as 30s, 5m or 1h 30m.";
    return std::nullopt;
  }
  if (!range.contains(static_cast<double>(*seconds))) {
    problem = range.problem([](double v) { return util::formatDuration(v); });
    return std::nullopt;
  }
  return std::to_string(*seconds);
}

std::string DurationElement::display(const std::string& value) const
{
  return value.empty() ? value : util::formatDuration(std::atof(value.c_str()));
}

void DurationElement::sync()
{
  FieldElement::sync();
  dom::attribute(this, "data-unit", std::atof(valueOf(this).c_str()) >= 60 ? "min" : "sec");
}

// --- search ------------------------------------------------------------------

void SearchElement::build()
{
  FieldElement::build();
  Rml::ElementPtr icon = dom::create("shard-icon", "search__icon");
  icon->SetAttribute("name", "search");
  box_->InsertBefore(std::move(icon), box_->GetFirstChild());
  clear_ = dom::add(box_, "button", "search__clear");
  clear_->SetAttribute("aria-label", "Clear");
  clear_->SetAttribute("icon", "x");
  keys_.add(this, "keydown", [this](Rml::Event& event) {
    const KeyChord chord = chordOf(event);
    if (wantsKey(chord.key, chord.modifiers)) {
      change("");
      event.StopImmediatePropagation();
    }
  }, true);
}

bool SearchElement::wantsKey(Rml::Input::KeyIdentifier key, int modifiers) const { return key == Rml::Input::KI_ESCAPE && !modifiers && !typed().empty(); }

void SearchElement::sync()
{
  FieldElement::sync();
  SetClass("search--empty", typed().empty());
}

void SearchElement::ProcessDefaultAction(Rml::Event& event)
{
  if (event == Rml::EventId::Click && dom::contains(clear_, event.GetTargetElement()))
    change("");
  FieldElement::ProcessDefaultAction(event);
}

} // namespace shard::ui

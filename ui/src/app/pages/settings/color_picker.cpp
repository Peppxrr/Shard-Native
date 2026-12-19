#include "app/pages/settings/color_picker.h"

#include "services/text.h"
#include "widgets/control.h"
#include "widgets/overlays.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace shard::ui::app::settings {

std::optional<std::string> parseHex(const std::string& text)
{
  std::string digits = services::lowerText(services::trimText(text));
  if (digits.starts_with('#'))
    digits.erase(0, 1);
  if (digits.find_first_not_of("0123456789abcdef") != std::string::npos)
    return std::nullopt;
  if (digits.size() == 3)
    digits = {digits[0], digits[0], digits[1], digits[1], digits[2], digits[2]};
  if (digits.size() != 6)
    return std::nullopt;
  return "#" + digits;
}

Hsv toHsv(const std::string& hex)
{
  const auto valid = parseHex(hex);
  const long number = valid ? std::strtol(valid->c_str() + 1, nullptr, 16) : 0;
  const auto part = [&](int shift) { return static_cast<double>((number >> shift) & 255) / 255; };
  const double r = part(16), g = part(8), b = part(0);
  const double most = std::max({r, g, b}), range = most - std::min({r, g, b});
  Hsv out;
  out.value = most;
  out.saturation = most > 0 ? range / most : 0;
  if (range > 0)
    out.hue = 60 * (most == r ? std::fmod((g - b) / range + 6, 6) : most == g ? (b - r) / range + 2 : (r - g) / range + 4);
  return out;
}

std::string toHex(const Hsv& color)
{
  const auto part = [&](double offset) {
    const double k = std::fmod(offset + color.hue / 60, 6);
    const double value = color.value * (1 - color.saturation * std::clamp(std::min(k, 4 - k), 0.0, 1.0));
    return static_cast<unsigned>(std::lround(std::clamp(value, 0.0, 1.0) * 255)) & 255u;
  };
  char text[16];
  std::snprintf(text, sizeof text, "#%02x%02x%02x", part(5), part(3), part(1));
  return text;
}

namespace {

class ColorPicker final : public View {
public:
  ColorPicker(std::string hex, std::function<void(const std::string&)> changed) : hex_(std::move(hex)), color_(toHsv(hex_)), changed_(std::move(changed)) {}
  std::string source() const override { return "rml/settings-color.rml"; }

  void mounted() override
  {
    show(true);
    follow("#color-hue", color_.hue, 1);
    follow("#color-saturation", color_.saturation, 100);
    follow("#color-value", color_.value, 100);
    on("#color-hex", "change", [this](Rml::Event& event) {
      const auto hex = parseHex(event.GetParameter<Rml::String>("value", ""));
      if (!hex || *hex == hex_)
        return;
      hex_ = *hex;
      color_ = toHsv(hex_);
      show(false); // not over what is being typed
      changed_(hex_);
    });
    on("#color-hex", "blur", [this](Rml::Event&) { show(true); });
  }

private:
  void follow(const char* slider, double& part, double whole)
  {
    on(slider, "change", [this, &part, whole](Rml::Event& event) {
      part = event.GetParameter<double>("value", 0) / whole;
      hex_ = toHex(color_);
      show(true);
      changed_(hex_);
    });
  }
  void show(bool field)
  {
    setValue(find("#color-hue"), numberText(color_.hue, 0));
    setValue(find("#color-saturation"), numberText(color_.saturation * 100, 0));
    setValue(find("#color-value"), numberText(color_.value * 100, 0));
    if (field)
      setValue(find("#color-hex"), hex_);
    find("#color-sample")->SetProperty("background-color", hex_);
  }

  std::string hex_;
  Hsv color_;
  std::function<void(const std::string&)> changed_;
};

} // namespace

void openColorPicker(Rml::Element* button, const std::string& hex, std::function<void(const std::string& hex)> changed)
{
  Overlays::get().openPopover({.anchor = button, .align = Align::End, .component = "color-picker"}, std::make_unique<ColorPicker>(hex, std::move(changed)));
}

} // namespace shard::ui::app::settings

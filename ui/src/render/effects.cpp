// Filter parameters and gradient setup follow RmlUi's official renderers
// (MIT, Copyright (c) 2019-2025 The RmlUi Team and contributors).
#include "render/effects.h"

#include <RmlUi/Core/DecorationTypes.h>
#include <RmlUi/Core/Log.h>
#include <RmlUi/Core/Variant.h>

#include <algorithm>
#include <cmath>
#include <type_traits>

namespace shard::ui {

using Rml::Vector2f;

namespace {
// RmlUi can be built to store either.
constexpr bool kColumns = std::is_same_v<Rml::Matrix4f, Rml::ColumnMajorMatrix4f>;
} // namespace

std::unique_ptr<Filter> compileFilter(const Rml::String& name, const Rml::Dictionary& parameters)
{
  auto filter = std::make_unique<Filter>();
  const float value = Rml::Get(parameters, "value", 1.f);
  // Rows of R, G and B: three factors and a constant.
  auto matrix = [&](const float(&rows)[12]) {
    filter->type = Filter::Type::ColourMatrix;
    std::copy(std::begin(rows), std::end(rows), filter->matrix);
    filter->matrix[15] = 1.f;
  };
  if (name == "opacity") {
    filter->value = value;
  } else if (name == "blur") {
    filter->type = Filter::Type::Blur;
    filter->value = Rml::Get(parameters, "sigma", 1.f);
  } else if (name == "drop-shadow") {
    filter->type = Filter::Type::DropShadow;
    filter->value = Rml::Get(parameters, "sigma", 0.f);
    filter->offset = Rml::Get(parameters, "offset", Vector2f(0.f));
    const Rml::ColourbPremultiplied c = Rml::Get(parameters, "color", Rml::Colourb()).ToPremultiplied();
    filter->colour = {c.red / 255.f, c.green / 255.f, c.blue / 255.f, c.alpha / 255.f};
  } else if (name == "brightness") {
    matrix({value, 0, 0, 0, 0, value, 0, 0, 0, 0, value, 0});
  } else if (name == "contrast") {
    const float g = 0.5f - 0.5f * value;
    matrix({value, 0, 0, g, 0, value, 0, g, 0, 0, value, g});
  } else if (name == "invert") {
    const float v = std::clamp(value, 0.f, 1.f), i = 1.f - 2.f * v;
    matrix({i, 0, 0, v, 0, i, 0, v, 0, 0, i, v});
  } else if (name == "grayscale") {
    const float v = std::clamp(value, 0.f, 1.f), k = 1.f - v, r = 0.2126f * v, g = 0.7152f * v, b = 0.0722f * v;
    matrix({r + k, g, b, 0, r, g + k, b, 0, r, g, b + k, 0});
  } else if (name == "sepia") {
    const float v = std::clamp(value, 0.f, 1.f), k = 1.f - v;
    matrix({0.393f * v + k, 0.769f * v, 0.189f * v, 0, 0.349f * v, 0.686f * v + k, 0.168f * v, 0, 0.272f * v, 0.534f * v,
            0.131f * v + k, 0});
  } else if (name == "saturate") {
    const float v = value;
    matrix({0.213f + 0.787f * v, 0.715f - 0.715f * v, 0.072f - 0.072f * v, 0, 0.213f - 0.213f * v, 0.715f + 0.285f * v,
            0.072f - 0.072f * v, 0, 0.213f - 0.213f * v, 0.715f - 0.715f * v, 0.072f + 0.928f * v, 0});
  } else if (name == "hue-rotate") {
    // Filter Effects Module Level 1, hue-rotate().
    const float s = std::sin(value), c = std::cos(value);
    matrix({0.213f + 0.787f * c - 0.213f * s, 0.715f - 0.715f * c - 0.715f * s, 0.072f - 0.072f * c + 0.928f * s, 0,
            0.213f - 0.213f * c + 0.143f * s, 0.715f + 0.285f * c + 0.140f * s, 0.072f - 0.072f * c - 0.283f * s, 0,
            0.213f - 0.213f * c - 0.787f * s, 0.715f - 0.715f * c + 0.715f * s, 0.072f + 0.928f * c + 0.072f * s, 0});
  } else {
    Rml::Log::Message(Rml::Log::LT_WARNING, "Unsupported filter '%s'.", name.c_str());
    return nullptr;
  }
  return filter;
}

bool compileGradient(const Rml::String& name, const Rml::Dictionary& parameters, GradientConstants& out)
{
  if (name == "linear-gradient") {
    out.p = Rml::Get(parameters, "p0", Vector2f(0.f));
    out.v = Rml::Get(parameters, "p1", Vector2f(0.f)) - out.p;
  } else if (name == "radial-gradient") {
    out.kind = 1;
    out.p = Rml::Get(parameters, "center", Vector2f(0.f));
    out.v = Vector2f(1.f) / Rml::Get(parameters, "radius", Vector2f(1.f));
  } else if (name == "conic-gradient") {
    out.kind = 2;
    out.p = Rml::Get(parameters, "center", Vector2f(0.f));
    const float angle = Rml::Get(parameters, "angle", 0.f);
    out.v = {std::cos(angle), std::sin(angle)};
  } else {
    Rml::Log::Message(Rml::Log::LT_WARNING, "Unsupported shader '%s'.", name.c_str());
    return false;
  }
  if (Rml::Get(parameters, "repeating", false))
    out.kind += 3;
  const auto stops = parameters.find("color_stop_list");
  if (stops == parameters.end() || stops->second.GetType() != Rml::Variant::COLORSTOPLIST)
    return false;
  const auto& list = stops->second.GetReference<Rml::ColorStopList>();
  if (list.size() > kMaxStops)
    Rml::Log::Message(Rml::Log::LT_WARNING, "A gradient has %d colour stops; only the first %d are drawn.",
                      static_cast<int>(list.size()), kMaxStops);
  out.stopCount = static_cast<int>(std::min<size_t>(list.size(), kMaxStops));
  for (int i = 0; i < out.stopCount; ++i) {
    const Rml::ColorStop& stop = list[static_cast<size_t>(i)];
    out.stops[i] = {stop.color.red / 255.f, stop.color.green / 255.f, stop.color.blue / 255.f, stop.color.alpha / 255.f};
    out.positions[i] = stop.position.number;
  }
  return out.stopCount > 0;
}

void blurTaps(float sigma, BlitConstants& out)
{
  // Two neighbouring taps become one bilinear fetch between them.
  float weights[kBlurRadius + 2] = {}, total = 0;
  for (int i = 0; i <= kBlurRadius; ++i) {
    weights[i] = std::exp(-static_cast<float>(i * i) / (2.f * sigma * sigma));
    total += i ? 2.f * weights[i] : weights[i];
  }
  out.tap[0] = {0, weights[0] / total, 0, 0};
  out.tapCount = 1;
  for (int i = 1; i <= kBlurRadius; i += 2) {
    const float w = weights[i] + weights[i + 1];
    if (w / total < 1e-5f)
      break;
    out.tap[out.tapCount++] = {(static_cast<float>(i) * weights[i] + static_cast<float>(i + 1) * weights[i + 1]) / w, w / total, 0, 0};
  }
}

VideoConstants videoConstants(const media::VideoFrame& frame, Vector2f size)
{
  VideoConstants c;
  c.uvScale = {static_cast<float>(frame.width) / size.x, static_cast<float>(frame.height) / size.y};
  c.chromaTexel = Vector2f(2.f) / size;
  c.transfer = frame.transfer == media::FrameTransfer::Pq ? 1 : frame.transfer == media::FrameTransfer::Hlg ? 2 : 0;
  c.wideGamut = frame.matrix == media::FrameMatrix::Bt2020;
  if (frame.format != media::FrameFormat::Bgra) {
    const bool deep = frame.format == media::FrameFormat::P010;
    const bool bt601 = frame.matrix == media::FrameMatrix::Bt601, bt2020 = frame.matrix == media::FrameMatrix::Bt2020;
    const float kr = bt601 ? 0.299f : bt2020 ? 0.2627f : 0.2126f;
    const float kb = bt601 ? 0.114f : bt2020 ? 0.0593f : 0.0722f;
    const float kg = 1.f - kr - kb;
    // P010 keeps ten bits at the top of sixteen; a 10-bit code is four 8-bit ones.
    const float top = deep ? 1023.f : 255.f, unpack = deep ? 65535.f / 65472.f : 1.f, step = deep ? 4.f : 1.f;
    const float yScale = frame.fullRange ? 1.f : top / (219.f * step), yOffset = frame.fullRange ? 0.f : -16.f / 219.f;
    const float cScale = frame.fullRange ? 1.f : top / (224.f * step), cOffset = -128.f * step / top * cScale;
    const float rv = 2.f * (1.f - kr), bu = 2.f * (1.f - kb), gu = -bu * kb / kg, gv = -rv * kr / kg;
    const float y = yScale * unpack, k = cScale * unpack;
    const float rows[12] = {y, 0,      rv * k, yOffset + rv * cOffset,        //
                            y, gu * k, gv * k, yOffset + (gu + gv) * cOffset, //
                            y, bu * k, 0,      yOffset + bu * cOffset};
    std::copy(std::begin(rows), std::end(rows), c.matrix);
  }
  return c;
}

void setTransform(DrawConstants& out, const Rml::Matrix4f& transform)
{
  for (int i = 0; i < 16; ++i)
    out.transform[i] = transform.data()[kColumns ? i : (i % 4) * 4 + i / 4];
}

bool isRotated(const Rml::Matrix4f& transform)
{
  const float* m = transform.data();
  for (const int i : {1, 4})
    if (std::fabs(m[i]) > 1e-4f)
      return true;
  for (const int i : {3, 7, 12, 13})
    if ((i < 8) == kColumns && std::fabs(m[i]) > 1e-6f)
      return true;
  return false;
}

} // namespace shard::ui

// What the graphics backends have in common: filters, gradients, blur weights
// and video colours, worked out on the CPU and handed to the shaders. The
// blocks have the layout of both a Direct3D constant buffer and a std140 block.
#pragma once

#include "shard/media/player.h"

#include <RmlUi/Core/Dictionary.h>
#include <RmlUi/Core/RenderInterface.h>

#include <cstdint>
#include <memory>

namespace shard::ui {

constexpr int kMaxStops = 16;
constexpr float kMaxBlurSigma = 4.f; // per pass; larger blurs run at a lower resolution
constexpr int kBlurRadius = 12;      // three sigma

struct DrawConstants {
  float transform[16]; // columns
  float translation[2];
  uint32_t masked, pad;
};

struct GradientConstants {
  int kind = 0, stopCount = 0; // 0 linear, 1 radial, 2 conic; +3 repeating
  Rml::Vector2f p, v, pad;
  Rml::Vector4f stops[kMaxStops];
  float positions[kMaxStops] = {};
};

struct BlitConstants {
  Rml::Vector4f dst, src, bounds;
  Rml::Vector2f dstSize, srcSize;
  Rml::Vector4f tint = {1, 1, 1, 1};
  float matrix[16] = {}; // rows
  Rml::Vector4f tap[8];
  Rml::Vector2f direction;
  int tapCount = 0;
  float pad = 0;
};

struct VideoConstants {
  float matrix[12] = {}; // rows
  Rml::Vector2f uvScale = {1, 1};
  int transfer = 0, wideGamut = 0;
  Rml::Vector2f chromaTexel, pad;
};

struct Filter {
  enum class Type : uint8_t { Opacity, Blur, DropShadow, ColourMatrix, Mask } type = Type::Opacity;
  float value = 1.f; // opacity, or sigma
  Rml::Vector2f offset;
  Rml::Vector4f colour;
  float matrix[16] = {}; // rows
};

// Null, with a message in the log, for one that does not exist.
std::unique_ptr<Filter> compileFilter(const Rml::String& name, const Rml::Dictionary& parameters);
// False likewise.
bool compileGradient(const Rml::String& name, const Rml::Dictionary& parameters, GradientConstants& out);

// Fills in the taps for one direction of a blur.
void blurTaps(float sigma, BlitConstants& out);

// For a frame whose planes lie in textures of `size` luma pixels; decoder
// surfaces are padded to whole blocks and only a part of them is picture.
VideoConstants videoConstants(const media::VideoFrame& frame, Rml::Vector2f size);

void setTransform(DrawConstants& out, const Rml::Matrix4f& transform);
// Rotation, skew or perspective: edges no longer follow the pixel grid.
bool isRotated(const Rml::Matrix4f& transform);

} // namespace shard::ui

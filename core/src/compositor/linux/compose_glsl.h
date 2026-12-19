// compositor/windows/compose.hlsl in GLSL: the same maths in the same order, so
// recordings of both systems look alike. See there for the reasoning.
//
// Every picture is stored with its first row at texture coordinate 0 and is
// drawn that way too, which is why the vertex shader turns Direct3D's clip
// space (y up) over instead of the pictures.
#pragma once

namespace shard::glsl {

// Uniform locations, in the order of DrawConstants.
enum Uniform { kDst, kUv, kUvBounds, kOutTexel, kMode, kTaps, kLevels };

inline constexpr char kVertex[] = R"GLSL(#version 440 core
layout(location = 0) uniform vec4 g_dst;
layout(location = 1) uniform vec4 g_uv;
out vec2 v_uv;
void main()
{
  vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
  vec2 at = mix(g_dst.xy, g_dst.zw, corner);
  gl_Position = vec4(at.x, -at.y, 0.0, 1.0);
  v_uv = mix(g_uv.xy, g_uv.zw, corner);
}
)GLSL";

#define SHARD_GLSL_SAMPLING R"GLSL(#version 440 core
layout(binding = 0) uniform sampler2D g_texture;
layout(location = 2) uniform vec4 g_uvBounds;
layout(location = 3) uniform vec2 g_outTexel;
layout(location = 4) uniform uint g_mode;
layout(location = 5) uniform uint g_taps;
layout(location = 6) uniform float g_levels;
in vec2 v_uv;

vec3 rec709ToRec2020(vec3 v)
{
  return vec3(dot(v, vec3(0.62740389593469903, 0.32928303837788370, 0.043313065687417225)),
              dot(v, vec3(0.069097289358232075, 0.91954039507545871, 0.011362315566309178)),
              dot(v, vec3(0.016391438875150280, 0.088013307877225749, 0.89559525324762401)));
}

vec3 rec2020ToRec709(vec3 v)
{
  return vec3(dot(v, vec3(1.6604910021084345, -0.58764113878854951, -0.072849863319884883)),
              dot(v, vec3(-0.12455047452159074, 1.1328998971259603, -0.0083494226043694768)),
              dot(v, vec3(-0.018150763354905303, -0.10057889800800739, 1.1187296613629127)));
}

vec3 srgbEncode(vec3 v)
{
  v = clamp(v, 0.0, 1.0);
  return mix(1.055 * pow(v, vec3(1.0 / 2.4)) - 0.055, 12.92 * v, lessThanEqual(v, vec3(0.0031308)));
}

vec3 srgbDecode(vec3 v)
{
  return mix(pow(v * (1.0 / 1.055) + 0.055 / 1.055, vec3(2.4)), v / 12.92, lessThanEqual(v, vec3(0.04045)));
}

vec3 pqDecode(vec3 v)
{
  vec3 c = pow(abs(v), vec3(1.0 / 78.84375));
  return pow(abs(max(c - 0.8359375, vec3(0.0)) / (18.8515625 - 18.6875 * c)), vec3(1.0 / 0.1593017578));
}

vec3 reinhard(vec3 v)
{
  v = clamp(v / (v + 1.0), 0.0, 1.0);
  return srgbDecode(pow(v, vec3(1.0 / 2.4)));
}

vec3 tap(vec2 uv)
{
  vec3 color = textureLod(g_texture, clamp(uv, g_uvBounds.xy, g_uvBounds.zw), 0.0).rgb;
  if (g_mode != 0u) {
    vec3 light = g_mode == 1u ? max(rec709ToRec2020(color * g_levels), vec3(0.0)) : pqDecode(color) * g_levels;
    color = srgbEncode(rec2020ToRec709(reinhard(light)));
  }
  return color;
}

vec3 sampleSource(vec2 uv)
{
  vec3 sum = vec3(0.0);
  for (uint y = 0u; y < g_taps; y++)
    for (uint x = 0u; x < g_taps; x++)
      sum += tap(uv + g_outTexel * ((vec2(float(x), float(y)) + 0.5) / float(g_taps) - 0.5));
  return sum / float(g_taps * g_taps);
}
)GLSL"

inline constexpr char kColor[] = SHARD_GLSL_SAMPLING R"GLSL(
layout(location = 0) out vec4 color;
void main() { color = vec4(sampleSource(v_uv), 1.0); }
)GLSL";

inline constexpr char kCursor[] = SHARD_GLSL_SAMPLING R"GLSL(
layout(location = 0) out vec4 color;
void main() { color = textureLod(g_texture, v_uv, 0.0); }
)GLSL";

inline constexpr char kLuma[] = SHARD_GLSL_SAMPLING R"GLSL(
layout(location = 0) out float luma;
void main() { luma = dot(sampleSource(v_uv), vec3(0.2126, 0.7152, 0.0722)) * (219.0 / 255.0) + 16.0 / 255.0; }
)GLSL";

inline constexpr char kChroma[] = SHARD_GLSL_SAMPLING R"GLSL(
layout(location = 0) out vec2 chroma;
void main()
{
  vec3 left = sampleSource(v_uv - vec2(g_outTexel.x, 0.0));
  vec3 right = sampleSource(v_uv);
  vec3 color = (left + right) * 0.5;
  float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
  chroma = vec2((color.b - luma) / 1.8556, (color.r - luma) / 1.5748) * (224.0 / 255.0) + 128.0 / 255.0;
}
)GLSL";

#undef SHARD_GLSL_SAMPLING

} // namespace shard::glsl

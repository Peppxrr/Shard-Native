// The shaders of windows/shaders/ui.hlsl in GLSL. What they compute is
// explained there and must stay the same.
#pragma once

namespace shard::ui::glsl {

// Before everything else. Both stages must declare the blocks alike.
inline constexpr char kBlocks[] = R"GLSL(#version 330 core
layout(std140) uniform Draw {
  mat4 transform;
  vec2 translation;
  uint maskEnabled;
  uint drawPad;
};
layout(std140) uniform Blit {
  vec4 dstRect;
  vec4 srcRect;
  vec4 srcBounds;
  vec2 dstSize, srcSize;
  vec4 tint;
  layout(row_major) mat4 colourMatrix;
  vec4 tap[8];
  vec2 tapDirection;
  int tapCount;
  float blitPad;
};
)GLSL";

// Targets are drawn upside down, so that their first row is the top one, as in
// Direct3D. Pixel coordinates are then the same as there.
inline constexpr char kMeshVertex[] = R"GLSL(
layout(location = 0) in vec2 position;
layout(location = 1) in vec4 colourIn;
layout(location = 2) in vec2 uvIn;
out vec4 vColour;
out vec2 vUv;
void main()
{
  vec4 p = transform * vec4(position + translation, 0.0, 1.0);
  gl_Position = vec4(p.x, -p.y, p.zw);
  vColour = colourIn;
  vUv = uvIn;
}
)GLSL";

inline constexpr char kRectVertex[] = R"GLSL(
out vec4 vColour;
out vec2 vUv;
void main()
{
  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);
  vec2 p = mix(dstRect.xy, dstRect.zw, corner);
  gl_Position = vec4(p / dstSize * 2.0 - 1.0, 0.0, 1.0);
  vColour = vec4(1.0);
  vUv = mix(srcRect.xy, srcRect.zw, corner);
}
)GLSL";

// What fragment shaders share; each program adds its main().
inline constexpr char kFragment[] = R"GLSL(
in vec4 vColour;
in vec2 vUv;
#ifdef KEEP
layout(location = 0, index = 0) out vec4 colour;
layout(location = 0, index = 1) out vec4 keep;
#else
out vec4 colour;
#endif
uniform sampler2D image;
uniform sampler2D second;
uniform sampler2D clipMask;

float maskHere() { return texelFetch(clipMask, ivec2(gl_FragCoord.xy), 0).r; }
float clipCoverage() { return maskEnabled != 0u ? maskHere() : 1.0; }
vec4 imageHere() { return texelFetch(image, ivec2(vUv), 0); }

layout(std140) uniform Gradient {
  int gradientKind;
  int stopCount;
  vec2 gradientP;
  vec2 gradientV;
  vec2 gradientPad;
  vec4 stopColour[16];
  vec4 stopPosition[4];
};
float stopAt(int i) { return stopPosition[i >> 2][i & 3]; }

float dither(vec2 p)
{
  return (fract(52.9829189 * fract(dot(floor(p), vec2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
}

vec4 gradient()
{
  bool repeating = gradientKind >= 3;
  int kind = repeating ? gradientKind - 3 : gradientKind;
  float t;
  vec2 d = vUv - gradientP;
  if (kind == 0)
    t = dot(gradientV, d) / dot(gradientV, gradientV);
  else if (kind == 1)
    t = length(gradientV * d);
  else {
    vec2 r = vec2(gradientV.x * d.x + gradientV.y * d.y, -gradientV.y * d.x + gradientV.x * d.y);
    t = 0.5 + atan(-r.x, r.y) / (2.0 * 3.14159265);
  }
  if (repeating) {
    float first = stopAt(0), range = max(stopAt(stopCount - 1) - first, 1e-6);
    t = first + (t - first) - range * floor((t - first) / range);
  }
  vec4 c = stopColour[0];
  for (int i = 1; i < stopCount; ++i)
    c = mix(c, stopColour[i], clamp((t - stopAt(i - 1)) / max(stopAt(i) - stopAt(i - 1), 1e-6), 0.0, 1.0));
  c.rgb = clamp(c.rgb + dither(gl_FragCoord.xy) * c.a, 0.0, c.a);
  return c;
}

vec4 inBounds(ivec2 p)
{
  return all(greaterThanEqual(p, ivec2(srcBounds.xy))) && all(lessThan(p, ivec2(srcBounds.zw))) ? texelFetch(image, p, 0) : vec4(0.0);
}

vec4 halve()
{
  ivec2 p = ivec2(floor(vUv - 0.5));
  return 0.25 * (inBounds(p) + inBounds(p + ivec2(1, 0)) + inBounds(p + ivec2(0, 1)) + inBounds(p + ivec2(1, 1)));
}

vec4 blur()
{
  vec4 sum = textureLod(image, vUv / srcSize, 0.0) * tap[0].y;
  for (int i = 1; i < tapCount; ++i) {
    vec2 o = tapDirection * tap[i].x;
    sum += (textureLod(image, (vUv + o) / srcSize, 0.0) + textureLod(image, (vUv - o) / srcSize, 0.0)) * tap[i].y;
  }
  return sum;
}

vec4 matrixed()
{
  vec4 c = imageHere();
  return vec4(clamp((colourMatrix * c).rgb, 0.0, c.a), c.a) * tint;
}

layout(std140) uniform Video {
  vec4 yuvToRgb[3];
  vec2 videoUvScale;
  int videoTransfer;
  int videoWideGamut;
  vec2 chromaTexel;
  vec2 videoPad;
};

vec3 pqToLinear(vec3 e)
{
  const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
  vec3 p = pow(max(e, 0.0), vec3(1.0 / m2));
  return pow(max(p - c1, 0.0) / (c2 - c3 * p), vec3(1.0 / m1));
}
vec3 hlgToLinear(vec3 e)
{
  const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
  vec3 scene = mix((exp((e - c) / a) + b) / 12.0, e * e / 3.0, lessThanEqual(e, vec3(0.5)));
  float y = dot(scene, vec3(0.2627, 0.6780, 0.0593));
  return scene * pow(max(y, 1e-6), 0.2) * 0.1;
}
vec3 linearToSrgb(vec3 c)
{
  c = clamp(c, 0.0, 1.0);
  return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThanEqual(c, vec3(0.0031308)));
}
vec3 toneMap(vec3 nits)
{
  const float white = 203.0;
  const float peak = 1000.0 / white, knee = 0.6;
  vec3 c = nits / white;
  float m = max(max(c.r, c.g), max(c.b, 1e-4));
  if (m <= knee)
    return c;
  const float s = 1.0 / ((peak - knee) / (1.0 - knee) - 1.0);
  float x = min((m - knee) / (peak - knee), 1.0);
  return c * ((knee + (1.0 - knee) * x * (1.0 + s) / (x + s)) / m);
}

vec4 finishVideo(vec3 rgb)
{
  if (videoTransfer != 0) {
    vec3 e = clamp(rgb, 0.0, 1.0);
    vec3 nits = (videoTransfer == 1 ? pqToLinear(e) : hlgToLinear(e)) * 10000.0;
    if (videoWideGamut != 0)
      nits = vec3(dot(vec3(1.6605, -0.5876, -0.0728), nits), dot(vec3(-0.1246, 1.1329, -0.0083), nits),
                  dot(vec3(-0.0182, -0.1006, 1.1187), nits));
    rgb = linearToSrgb(toneMap(max(nits, 0.0)));
  }
  return vec4(clamp(rgb, 0.0, 1.0), 1.0) * vColour * clipCoverage();
}

vec4 videoYuv()
{
  vec2 uv = vUv * videoUvScale;
  vec4 yuv = vec4(texture(image, uv).r, texture(second, vec2(uv.x + 0.25 * chromaTexel.x, uv.y)).rg, 1.0);
  return finishVideo(vec3(dot(yuvToRgb[0], yuv), dot(yuvToRgb[1], yuv), dot(yuvToRgb[2], yuv)));
}
)GLSL";

// In the order of GpuBackend::Program.
inline constexpr const char* kMains[] = {
    "colour = vColour * clipCoverage();",                                       // Colour
    "colour = vColour * texture(image, vUv) * clipCoverage();",                 // Texture
    "colour = vec4(vColour.a);",                                                // MaskDraw
    "colour = vec4(vColour.a * maskHere());",                                   // MaskIntersect
    "colour = vColour * gradient() * clipCoverage();",                          // Gradient
    "colour = videoYuv();",                                                     // VideoYuv
    "colour = finishVideo(texture(image, vUv * videoUvScale).rgb);",            // VideoRgb
    "colour = imageHere() * tint * clipCoverage();",                            // Copy
    "float c = clipCoverage(); colour = imageHere() * tint * c; keep = vec4(c);", // Replace
    "colour = matrixed();",                                                     // ColourMatrix
    "colour = imageHere() * texelFetch(second, ivec2(vUv), 0).a;",              // BlendMask
    "colour = inBounds(ivec2(floor(vUv))).a * tint;",                           // Shadow
    "colour = halve();",                                                        // Halve
    "colour = blur();",                                                         // Blur
    "colour = textureLod(image, vUv / srcSize, 0.0);",                          // Scale
};

} // namespace shard::ui::glsl

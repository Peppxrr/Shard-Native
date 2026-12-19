// Scene composition and NV12 conversion. Compiled at build time with fxc.
// The colour math follows OBS (libobs/data/color.effect,
// format_conversion.effect), so recordings match the old app.

cbuffer Draw : register(b0)
{
  float4 g_dst;      // clip space: left, top, right, bottom
  float4 g_uv;       // source uv at those corners (flipped sources swap top/bottom)
  float4 g_uvBounds; // sampling never leaves the crop: min.xy, max.xy
  float2 g_outTexel; // source uv covered by one output pixel
  uint g_mode;       // 0 sRGB, 1 scRGB, 2 HDR10 PQ
  uint g_taps;       // per axis; > 1 when shrinking by more than 2x
  float g_levels;    // linear multiplier of the HDR modes
  float3 g_pad;
};

Texture2D<float4> g_texture : register(t0);
SamplerState g_linear : register(s0);

struct Vertex {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

Vertex vsQuad(uint id : SV_VertexID)
{
  Vertex v;
  const float2 corner = float2(id & 1, id >> 1);
  v.position = float4(lerp(g_dst.xy, g_dst.zw, corner), 0, 1);
  v.uv = lerp(g_uv.xy, g_uv.zw, corner);
  return v;
}

float3 rec709ToRec2020(float3 v)
{
  return float3(dot(v, float3(0.62740389593469903, 0.32928303837788370, 0.043313065687417225)),
                dot(v, float3(0.069097289358232075, 0.91954039507545871, 0.011362315566309178)),
                dot(v, float3(0.016391438875150280, 0.088013307877225749, 0.89559525324762401)));
}

float3 rec2020ToRec709(float3 v)
{
  return float3(dot(v, float3(1.6604910021084345, -0.58764113878854951, -0.072849863319884883)),
                dot(v, float3(-0.12455047452159074, 1.1328998971259603, -0.0083494226043694768)),
                dot(v, float3(-0.018150763354905303, -0.10057889800800739, 1.1187296613629127)));
}

float3 srgbEncode(float3 v)
{
  v = saturate(v);
  return v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
}

float3 srgbDecode(float3 v) { return v <= 0.04045 ? v / 12.92 : pow(mad(v, 1.0 / 1.055, 0.055 / 1.055), 2.4); }

float3 pqDecode(float3 v)
{
  const float3 c = pow(abs(v), 1.0 / 78.84375);
  return pow(abs(max(c - 0.8359375, 0) / (18.8515625 - 18.6875 * c)), 1.0 / 0.1593017578);
}

float3 reinhard(float3 v)
{
  v = saturate(v / (v + 1));
  return srgbDecode(pow(v, 1.0 / 2.4));
}

// One bilinear tap, converted to the sRGB-encoded SDR canvas.
float3 tap(float2 uv)
{
  float3 color = g_texture.SampleLevel(g_linear, clamp(uv, g_uvBounds.xy, g_uvBounds.zw), 0).rgb;
  [branch] if (g_mode != 0) {
    const float3 light = g_mode == 1 ? max(rec709ToRec2020(color * g_levels), 0) : pqDecode(color) * g_levels;
    color = srgbEncode(rec2020ToRec709(reinhard(light)));
  }
  return color;
}

// Colour of one output pixel. Bilinear like the old app; shrinking by more than
// 2x averages several taps, where a single one would skip source pixels.
float3 sampleSource(float2 uv)
{
  // One tap lands on uv itself.
  float3 sum = 0;
  [loop] for (uint y = 0; y < g_taps; y++)
    [loop] for (uint x = 0; x < g_taps; x++)
      sum += tap(uv + g_outTexel * ((float2(x, y) + 0.5) / g_taps - 0.5));
  return sum / (g_taps * g_taps);
}

float4 psColor(Vertex v) : SV_Target { return float4(sampleSource(v.uv), 1); }

// Mouse pointer: straight alpha, blended over the canvas.
float4 psCursor(Vertex v) : SV_Target { return g_texture.SampleLevel(g_linear, v.uv, 0); }

// Rec.709 limited range from sRGB-encoded values.
float psLuma(Vertex v) : SV_Target
{
  return dot(sampleSource(v.uv), float3(0.2126, 0.7152, 0.0722)) * (219.0 / 255.0) + 16.0 / 255.0;
}

// A chroma sample sits on the left column of its 2x2 block, halfway between its
// rows (the H.264 default siting). v.uv is the centre of the block, so half an
// output pixel to each side of the left column gives a 1-2-1 filter.
float2 psChroma(Vertex v) : SV_Target
{
  const float3 left = sampleSource(v.uv - float2(g_outTexel.x, 0));
  const float3 right = sampleSource(v.uv);
  const float3 color = (left + right) * 0.5;
  const float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
  return float2((color.b - luma) / 1.8556, (color.r - luma) / 1.5748) * (224.0 / 255.0) + 128.0 / 255.0;
}

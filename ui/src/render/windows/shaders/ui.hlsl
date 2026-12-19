// Every shader of the Direct3D 11 backend. Each PS_/VS_ entry point is compiled
// at build time (see src/render/CMakeLists.txt).
//
// Colours are premultiplied and blended in sRGB space, as in web browsers, so
// all textures and targets are plain UNORM formats.

cbuffer Draw : register(b0)
{
    column_major float4x4 transform;
    float2 translation;
    uint maskEnabled;
    uint drawPad;
};

struct VertexIn { float2 position : POSITION; float4 colour : COLOR; float2 uv : TEXCOORD; };
struct Varying { float4 position : SV_Position; float4 colour : COLOR; float2 uv : TEXCOORD; };

Texture2D image : register(t0);
Texture2D second : register(t1);
Texture2D<float> clipMask : register(t3);
SamplerState linearWrap : register(s0);
SamplerState linearBorder : register(s1); // transparent outside
SamplerState linearClamp : register(s2);

// Coverage of the active clip mask at this pixel.
float clipCoverage(float4 position)
{
    return maskEnabled ? clipMask.Load(int3(position.xy, 0)) : 1.0;
}

Varying VS_Main(VertexIn v)
{
    Varying o;
    o.position = mul(transform, float4(v.position + translation, 0.0, 1.0));
    o.colour = v.colour;
    o.uv = v.uv;
    return o;
}

float4 PS_Colour(Varying v) : SV_Target { return v.colour * clipCoverage(v.position); }
float4 PS_Texture(Varying v) : SV_Target { return v.colour * image.Sample(linearWrap, v.uv) * clipCoverage(v.position); }

// --- clip mask ---------------------------------------------------------------
// The mask holds coverage, not a yes/no stencil, so rounded clips are smooth.
float4 PS_MaskDraw(Varying v) : SV_Target { return v.colour.aaaa; }
float4 PS_MaskIntersect(Varying v) : SV_Target { return (v.colour.a * clipMask.Load(int3(v.position.xy, 0))).xxxx; }

// --- gradients ---------------------------------------------------------------
#define MAX_STOPS 16
cbuffer Gradient : register(b1)
{
    int gradientKind; // 0 linear, 1 radial, 2 conic; +3 repeating
    int stopCount;
    float2 gradientP;
    float2 gradientV;
    float2 gradientPad;
    float4 stopColour[MAX_STOPS];
    float4 stopPosition[MAX_STOPS / 4];
};
float stopAt(int i) { return stopPosition[i >> 2][i & 3]; }

// Half an 8-bit step of ordered noise: wide, dark gradients band visibly without it.
float dither(float2 p)
{
    return (frac(52.9829189 * frac(dot(floor(p), float2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
}

float4 PS_Gradient(Varying v) : SV_Target
{
    const bool repeating = gradientKind >= 3;
    const int kind = repeating ? gradientKind - 3 : gradientKind;
    float t;
    const float2 d = v.uv - gradientP;
    if (kind == 0)
        t = dot(gradientV, d) / dot(gradientV, gradientV);
    else if (kind == 1)
        t = length(gradientV * d);
    else {
        const float2 r = float2(gradientV.x * d.x + gradientV.y * d.y, -gradientV.y * d.x + gradientV.x * d.y);
        t = 0.5 + atan2(-r.x, r.y) / (2.0 * 3.14159265);
    }
    if (repeating) {
        const float first = stopAt(0), range = max(stopAt(stopCount - 1) - first, 1e-6);
        t = first + (t - first) - range * floor((t - first) / range);
    }
    float4 colour = stopColour[0];
    for (int i = 1; i < stopCount; ++i)
        colour = lerp(colour, stopColour[i], saturate((t - stopAt(i - 1)) / max(stopAt(i) - stopAt(i - 1), 1e-6)));
    colour.rgb = clamp(colour.rgb + dither(v.position.xy) * colour.a, 0.0, colour.a);
    return v.colour * colour * clipCoverage(v.position);
}

// --- layers and filters ------------------------------------------------------
// These draw a rectangle of one target into another; all units are pixels.
cbuffer Blit : register(b2)
{
    float4 dstRect;   // x0 y0 x1 y1
    float4 srcRect;   // sampled over dstRect
    float4 srcBounds; // texels outside are treated as transparent
    float2 dstSize, srcSize;
    float4 tint;
    row_major float4x4 colourMatrix;
    float4 tap[8];    // x: offset in texels, y: weight
    float2 tapDirection;
    int tapCount;
    float blitPad;
};

Varying VS_Blit(uint id : SV_VertexID)
{
    const float2 corner = float2(id & 1, id >> 1);
    const float2 p = lerp(dstRect.xy, dstRect.zw, corner);
    Varying o;
    o.position = float4(p.x / dstSize.x * 2.0 - 1.0, 1.0 - p.y / dstSize.y * 2.0, 0.0, 1.0);
    o.colour = 1.0;
    o.uv = lerp(srcRect.xy, srcRect.zw, corner);
    return o;
}

float4 PS_Copy(Varying v) : SV_Target { return image.Load(int3(v.uv, 0)) * tint * clipCoverage(v.position); }

// Replacing under a soft mask keeps 1 - coverage of the destination, which needs
// the coverage as a second blend source.
struct ReplaceOut { float4 colour : SV_Target0; float4 keep : SV_Target1; };
ReplaceOut PS_Replace(Varying v)
{
    const float coverage = clipCoverage(v.position);
    ReplaceOut o;
    o.colour = image.Load(int3(v.uv, 0)) * tint * coverage;
    o.keep = coverage;
    return o;
}

float4 PS_ColourMatrix(Varying v) : SV_Target
{
    // Constant terms are scaled by alpha because the colour is premultiplied.
    const float4 c = image.Load(int3(v.uv, 0));
    const float3 rgb = mul((float3x3)colourMatrix, c.rgb) + colourMatrix._m03_m13_m23 * c.a;
    return float4(clamp(rgb, 0.0, c.a), c.a) * tint;
}

float4 PS_BlendMask(Varying v) : SV_Target { return image.Load(int3(v.uv, 0)) * second.Load(int3(v.uv, 0)).a; }

float4 inBounds(int2 p)
{
    return all(p >= (int2)srcBounds.xy) && all(p < (int2)srcBounds.zw) ? image.Load(int3(p, 0)) : 0.0;
}

// Alpha of the source in one colour, shifted: the start of a drop shadow.
float4 PS_Shadow(Varying v) : SV_Target { return inBounds((int2)floor(v.uv)).a * tint; }

// Exact 2x2 average that never reads outside the source region.
float4 PS_Halve(Varying v) : SV_Target
{
    const int2 p = (int2)floor(v.uv - 0.5);
    return 0.25 * (inBounds(p) + inBounds(p + int2(1, 0)) + inBounds(p + int2(0, 1)) + inBounds(p + int2(1, 1)));
}

float4 PS_Blur(Varying v) : SV_Target
{
    float4 sum = image.SampleLevel(linearBorder, v.uv / srcSize, 0) * tap[0].y;
    for (int i = 1; i < tapCount; ++i) {
        const float2 o = tapDirection * tap[i].x;
        sum += (image.SampleLevel(linearBorder, (v.uv + o) / srcSize, 0) + image.SampleLevel(linearBorder, (v.uv - o) / srcSize, 0)) * tap[i].y;
    }
    return sum;
}

float4 PS_Scale(Varying v) : SV_Target { return image.SampleLevel(linearBorder, v.uv / srcSize, 0); }

// --- video -------------------------------------------------------------------
// Decoders hand out slices of one texture array; the views select the slice.
Texture2DArray<float> luma : register(t0);
Texture2DArray<float2> chroma : register(t1);
Texture2DArray rgbVideo : register(t0);
cbuffer Video : register(b1)
{
    row_major float3x4 yuvToRgb; // includes range expansion
    float2 videoUvScale;         // the visible part of a decoder surface with padding
    int videoTransfer;           // 0 SDR, 1 PQ, 2 HLG
    int videoWideGamut;          // BT.2020 primaries
    float2 chromaTexel;
    float2 videoPad;
};

float3 pqToLinear(float3 e) // nits / 10000
{
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    const float3 p = pow(max(e, 0.0), 1.0 / m2);
    return pow(max(p - c1, 0.0) / (c2 - c3 * p), 1.0 / m1);
}
float3 hlgToLinear(float3 e) // nits / 10000 for a 1000 nit display
{
    const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
    const float3 scene = e <= 0.5 ? e * e / 3.0 : (exp((e - c) / a) + b) / 12.0;
    const float y = dot(scene, float3(0.2627, 0.6780, 0.0593));
    return scene * pow(max(y, 1e-6), 0.2) * 0.1;
}
float3 linearToSrgb(float3 c)
{
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}
// Rolls highlights off on the brightest channel, which keeps the hue. Linear up
// to the knee, then a curve with matching slope that reaches 1 at the peak.
float3 toneMap(float3 nits)
{
    const float white = 203.0; // BT.2408 reference white
    const float peak = 1000.0 / white, knee = 0.6;
    const float3 c = nits / white;
    const float m = max(max(c.r, c.g), max(c.b, 1e-4));
    if (m <= knee)
        return c;
    const float s = 1.0 / ((peak - knee) / (1.0 - knee) - 1.0);
    const float x = min((m - knee) / (peak - knee), 1.0);
    return c * ((knee + (1.0 - knee) * x * (1.0 + s) / (x + s)) / m);
}

float4 finishVideo(float3 rgb, Varying v)
{
    if (videoTransfer != 0) {
        float3 nits = (videoTransfer == 1 ? pqToLinear(saturate(rgb)) : hlgToLinear(saturate(rgb))) * 10000.0;
        if (videoWideGamut)
            nits = mul(float3x3(1.6605, -0.5876, -0.0728, -0.1246, 1.1329, -0.0083, -0.0182, -0.1006, 1.1187), nits);
        rgb = linearToSrgb(toneMap(max(nits, 0.0)));
    }
    return float4(saturate(rgb), 1.0) * v.colour * clipCoverage(v.position);
}

float4 PS_VideoYuv(Varying v) : SV_Target
{
    const float2 uv = v.uv * videoUvScale;
    // Chroma is sited on the left luma sample (4:2:0 "left", what H.264, HEVC and AV1 encoders write).
    const float y = luma.Sample(linearClamp, float3(uv, 0.0));
    const float2 c = chroma.Sample(linearClamp, float3(uv.x + 0.25 * chromaTexel.x, uv.y, 0.0));
    return finishVideo(mul(yuvToRgb, float4(y, c, 1.0)), v);
}
float4 PS_VideoRgb(Varying v) : SV_Target { return finishVideo(rgbVideo.Sample(linearClamp, float3(v.uv * videoUvScale, 0.0)).rgb, v); }

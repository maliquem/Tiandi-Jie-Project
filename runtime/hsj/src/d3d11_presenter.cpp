#include "d3d11_presenter.h"

#include "fmv_subtitles.h"
#include "runtime_util.h"

#include <d3dcompiler.h>
#include <mmsystem.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace hsj {
namespace {

struct alignas(16) PresentCB {
    float srcW;
    float srcH;
    int32_t crtMode;
    float scanlineStrength;
    float maskStrength;
    float bloomStrength;
    float logicalW;
    float logicalH;
    int32_t isHd4x;
    int32_t prevIsHd4x;
    float temporalAlpha;
    int32_t hasPrevTex;
    float subPixelOffsetX;
    float subPixelOffsetY;
    int32_t interpMode;
    float crtSharpness;
    float crtCurvature;
    float crtBrightness;
    int32_t hasFgTex;
    float pad1;
};
static_assert(sizeof(PresentCB) == 80, "PresentCB must be 16-byte aligned");

struct alignas(16) HdOverlayCB {
    float srcW;
    float srcH;
    float dstX;
    float dstY;
    float quadW;
    float quadH;
    float srcX;
    float srcY;
    float picW;
    float picH;
    float fadeScale;
    float tolerance;
    int32_t flipX;
    int32_t pad0;
    int32_t pad1;
    int32_t pad2;
};
static_assert(sizeof(HdOverlayCB) == 64, "HdOverlayCB must be 16-byte aligned");

constexpr size_t kMaxGpuHdCacheBytes = 160u * 1024u * 1024u;

// Embedded HLSL:
//   - VSMain / PSMain: sharp anti-shimmer 1x pixel scaling + optional 4x HD composite + 480-line CRT presets.
//   - VSHdQuadMain / PSHdOverlayMain: 4x Bucket-B 2D illustration compositor with exact 1x RGB565/RGB555 occlusion mask.
//   - PSSubtitleMain: high-resolution FMV subtitle overlay alpha pass.
static constexpr const char kShaderSource[] = R"HLSL(
cbuffer PresentCB : register(b0) {
    float2 uSrcSize;
    int    uCrtMode;
    float  uScanlineStrength;
    float  uMaskStrength;
    float  uBloomStrength;
    float2 uLogicalSize;
    int    uIsHd4x;
    int    uPrevIsHd4x;
    float  uTemporalAlpha;
    int    uHasPrevTex;
    float2 uSubPixelOffset;
    int    uInterpMode;
    float  uCrtSharpness;
    float  uCrtCurvature;
    float  uCrtBrightness;
    int    uHasFgTex;
    float  uPresentPad;
};

cbuffer HdOverlayCB : register(b1) {
    float2 uHdSrcSize;
    float2 uQuadDstPos;
    float2 uQuadSize;
    float2 uQuadSrcPos;
    float2 uPicSize;
    float  uFadeScale;
    float  uTolerance;
    int    uFlipX;
    int3   uPad;
};

Texture2D    uFrameTex : register(t0);
Texture2D    uHdTex    : register(t1);
Texture2D    uRefTex   : register(t2);
Texture2D    uPrevTex  : register(t3);
Texture2D    uFgTex    : register(t4);
SamplerState uLinear   : register(s0);
SamplerState uPoint    : register(s1);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

struct HdVSOut {
    float4 pos      : SV_Position;
    float2 screenUv : TEXCOORD0;
    float2 picUv    : TEXCOORD1;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 pos = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? -3.0 : 1.0);
    o.pos = float4(pos, 0.0, 1.0);
    o.uv  = float2((pos.x + 1.0) * 0.5, (1.0 - pos.y) * 0.5);
    return o;
}

HdVSOut VSHdQuadMain(uint vid : SV_VertexID) {
    float2 corner = float2(0.0, 0.0);
    if (vid == 1 || vid == 3 || vid == 4) corner.x = 1.0;
    if (vid == 2 || vid == 4 || vid == 5) corner.y = 1.0;

    float2 scrPx = uQuadDstPos + corner * uQuadSize;
    float2 scrUv = scrPx / uHdSrcSize;
    float2 ndc = float2(scrUv.x * 2.0 - 1.0, 1.0 - scrUv.y * 2.0);

    HdVSOut o;
    o.pos = float4(ndc, 0.0, 1.0);
    o.screenUv = scrUv;
    float2 puv = (uQuadSrcPos + corner * uQuadSize) / uPicSize;
    if (uFlipX != 0) {
        puv.x = 1.0 - puv.x;
    }
    o.picUv = puv;
    return o;
}

float4 PSHdOverlayMain(HdVSOut inp) : SV_Target {
    if (inp.screenUv.x < 0.0 || inp.screenUv.x >= 1.0 || inp.screenUv.y < 0.0 || inp.screenUv.y >= 1.0) {
        discard;
    }
    if (inp.picUv.x < 0.0 || inp.picUv.x >= 1.0 || inp.picUv.y < 0.0 || inp.picUv.y >= 1.0) {
        discard;
    }

    float4 ref = uRefTex.Sample(uPoint, inp.picUv);
    if (ref.a < 0.5) {
        discard;
    }

    float3 fb = uFrameTex.Sample(uPoint, inp.screenUv).rgb;
    float3 expected = ref.rgb * uFadeScale;
    float3 diff = abs(fb - expected);
    if (max(diff.r, max(diff.g, diff.b)) > uTolerance) {
        discard;
    }

    float4 hd = uHdTex.Sample(uLinear, inp.picUv);
    if (hd.a < 0.02) {
        discard;
    }
    return float4(saturate(hd.rgb * uFadeScale), hd.a);
}

float2 SharpPixelUVWithFw(float2 uv, float2 srcSize, float2 fw) {
    float2 texel = uv * srcSize;
    float2 t = texel - 0.5;
    float2 snapped = floor(t) + 0.5 + clamp((frac(t) - 0.5) / fw + 0.5, 0.0, 1.0);
    return snapped / srcSize;
}

float ToLinear1(float c) {
    c = max(c, 0.0);
    return (c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
}

float3 ToLinear(float3 c) {
    return float3(ToLinear1(c.r), ToLinear1(c.g), ToLinear1(c.b));
}

float ToSrgb1(float c) {
    c = max(c, 0.0);
    return (c < 0.0031308) ? (c * 12.92) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

float3 ToSrgb(float3 c) {
    return float3(ToSrgb1(c.r), ToSrgb1(c.g), ToSrgb1(c.b));
}

// Timothy Lottes CRT-Lottes helpers (piecewise sRGB 2.4, Gaussian beam & masks).
float Gaus(float pos, float scale) {
    return exp2(scale * pos * pos);
}

float2 Dist(float2 pos, float2 res) {
    pos = pos * res;
    return -((pos - floor(pos)) - float2(0.5, 0.5));
}

float3 FetchTex(bool usePrev, float2 pos, float2 off, float2 res) {
    pos = (floor(pos * res + off) + float2(0.5, 0.5)) / res;
    if (max(abs(pos.x - 0.5), abs(pos.y - 0.5)) > 0.5) {
        return float3(0.0, 0.0, 0.0);
    }
    float3 c = usePrev ? uPrevTex.SampleLevel(uPoint, pos, 0.0).rgb
                       : uFrameTex.SampleLevel(uPoint, pos, 0.0).rgb;
    return ToLinear(c);
}

float3 Horz3(bool usePrev, float2 pos, float off, float2 res) {
    float3 b = FetchTex(usePrev, pos, float2(-1.0, off), res);
    float3 c = FetchTex(usePrev, pos, float2( 0.0, off), res);
    float3 d = FetchTex(usePrev, pos, float2( 1.0, off), res);
    float dst = Dist(pos, res).x;
    float scale = -max(uCrtSharpness, 1.0);
    float wb = Gaus(dst - 1.0, scale);
    float wc = Gaus(dst + 0.0, scale);
    float wd = Gaus(dst + 1.0, scale);
    return (b * wb + c * wc + d * wd) / (wb + wc + wd);
}

float3 Horz5(bool usePrev, float2 pos, float off, float2 res) {
    float3 a = FetchTex(usePrev, pos, float2(-2.0, off), res);
    float3 b = FetchTex(usePrev, pos, float2(-1.0, off), res);
    float3 c = FetchTex(usePrev, pos, float2( 0.0, off), res);
    float3 d = FetchTex(usePrev, pos, float2( 1.0, off), res);
    float3 e = FetchTex(usePrev, pos, float2( 2.0, off), res);
    float dst = Dist(pos, res).x;
    float scale = -max(uCrtSharpness, 1.0);
    float wa = Gaus(dst - 2.0, scale);
    float wb = Gaus(dst - 1.0, scale);
    float wc = Gaus(dst + 0.0, scale);
    float wd = Gaus(dst + 1.0, scale);
    float we = Gaus(dst + 2.0, scale);
    return (a * wa + b * wb + c * wc + d * wd + e * we) / (wa + wb + wc + wd + we);
}

float3 HorzBloom5(bool usePrev, float2 pos, float off, float2 res) {
    float3 a = FetchTex(usePrev, pos, float2(-2.0, off), res);
    float3 b = FetchTex(usePrev, pos, float2(-1.0, off), res);
    float3 c = FetchTex(usePrev, pos, float2( 0.0, off), res);
    float3 d = FetchTex(usePrev, pos, float2( 1.0, off), res);
    float3 e = FetchTex(usePrev, pos, float2( 2.0, off), res);
    float dst = Dist(pos, res).x;
    const float scale = -1.5;
    float wa = Gaus(dst - 2.0, scale);
    float wb = Gaus(dst - 1.0, scale);
    float wc = Gaus(dst + 0.0, scale);
    float wd = Gaus(dst + 1.0, scale);
    float we = Gaus(dst + 2.0, scale);
    return (a * wa + b * wb + c * wc + d * wd + e * we) / (wa + wb + wc + wd + we);
}

float Scan(float2 pos, float off, float2 res, float hardScan) {
    float dst = Dist(pos, res).y;
    return Gaus(dst + off, hardScan);
}

float3 Tri(bool usePrev, float2 pos, float2 res, float hardScan) {
    float3 b = Horz5(usePrev, pos, 0.0, res);
    if (uScanlineStrength <= 0.001) {
        return b;
    }
    float3 a = Horz3(usePrev, pos, -1.0, res);
    float3 c = Horz3(usePrev, pos,  1.0, res);
    float wa = Scan(pos, -1.0, res, hardScan);
    float wb = Scan(pos,  0.0, res, hardScan);
    float wc = Scan(pos,  1.0, res, hardScan);
    return lerp(b, a * wa + b * wb + c * wc, saturate(uScanlineStrength / 0.35));
}

float3 Bloom1x(bool usePrev, float2 pos, float2 res) {
    float3 a = HorzBloom5(usePrev, pos, -1.0, res);
    float3 b = HorzBloom5(usePrev, pos,  0.0, res);
    float3 c = HorzBloom5(usePrev, pos,  1.0, res);
    float dst = Dist(pos, res).y;
    float wa = Gaus(dst - 1.0, -2.0);
    float wb = Gaus(dst + 0.0, -2.0);
    float wc = Gaus(dst + 1.0, -2.0);
    return (a * wa + b * wb + c * wc) / (wa + wb + wc);
}

float3 Mask(float2 pos) {
    if (uMaskStrength <= 0.001) {
        return float3(1.0, 1.0, 1.0);
    }
    // Balanced triad around 1.0: (maskLight + 2 * maskDark) / 3 == 1.0.
    float maskDark = 1.0 - uMaskStrength * 0.6;
    float maskLight = 1.0 + uMaskStrength * 1.2;
    float3 mask = float3(maskDark, maskDark, maskDark);

    if (uCrtMode == 1) {
        // Lottes Shadow Mask (shadowMask = 3): staggered 6-pixel triad.
        pos.x += pos.y * 3.0;
        pos.x = frac(pos.x / 6.0);
    } else {
        // Lottes Aperture Grille (shadowMask = 2): 3-pixel vertical stripes.
        pos.x = frac(pos.x / 3.0);
    }

    if (pos.x < 0.333) {
        mask.r = maskLight;
    } else if (pos.x < 0.666) {
        mask.g = maskLight;
    } else {
        mask.b = maskLight;
    }
    return mask;
}

float2 WarpUV(float2 uv, float curv) {
    if (curv <= 0.0001) {
        return uv;
    }
    float2 p = uv * 2.0 - 1.0;
    p *= float2(1.0 + (p.y * p.y) * curv * 0.5, 1.0 + (p.x * p.x) * curv);
    return p * 0.5 + 0.5;
}

float3 SamplePresentColor(bool usePrev, float2 uv, float2 fw, float hardScan, float scanBlend, float2 glassPos) {
    bool isHd = usePrev ? (uPrevIsHd4x != 0) : (uIsHd4x != 0);
    float2 logSize = max(uLogicalSize, float2(1.0, 1.0));
    float2 texRes = isHd ? (logSize * 4.0) : logSize;

    if (uCrtMode == 0) {
        float2 suv = isHd ? uv : SharpPixelUVWithFw(uv, logSize, fw);
        return usePrev ? uPrevTex.SampleLevel(uLinear, suv, 0.0).rgb
                       : uFrameTex.SampleLevel(uLinear, suv, 0.0).rgb;
    }

    float3 lin;
    if (isHd) {
        float3 center = ToLinear(usePrev ? uPrevTex.SampleLevel(uLinear, uv, 0.0).rgb
                                         : uFrameTex.SampleLevel(uLinear, uv, 0.0).rgb);
        if (uScanlineStrength <= 0.001) {
            lin = center;
        } else {
            float dy = 1.0 / max(logSize.y, 1.0);
            float3 prevLine = ToLinear(usePrev ? uPrevTex.SampleLevel(uLinear, uv - float2(0.0, dy), 0.0).rgb
                                               : uFrameTex.SampleLevel(uLinear, uv - float2(0.0, dy), 0.0).rgb);
            float3 nextLine = ToLinear(usePrev ? uPrevTex.SampleLevel(uLinear, uv + float2(0.0, dy), 0.0).rgb
                                               : uFrameTex.SampleLevel(uLinear, uv + float2(0.0, dy), 0.0).rgb);
            float2 scanRes = float2(texRes.x, max(logSize.y, 1.0));
            float wa = Scan(uv, -1.0, scanRes, hardScan);
            float wb = Scan(uv,  0.0, scanRes, hardScan);
            float wc = Scan(uv,  1.0, scanRes, hardScan);
            float3 tri = prevLine * wa + center * wb + nextLine * wc;
            lin = lerp(center, tri, scanBlend);
        }

        if (uBloomStrength > 0.001) {
            float2 dx = float2(1.0 / max(texRes.x, 1.0), 0.0);
            float3 b1 = ToLinear(usePrev ? uPrevTex.SampleLevel(uLinear, uv - dx, 0.0).rgb
                                         : uFrameTex.SampleLevel(uLinear, uv - dx, 0.0).rgb)
                      + ToLinear(usePrev ? uPrevTex.SampleLevel(uLinear, uv + dx, 0.0).rgb
                                         : uFrameTex.SampleLevel(uLinear, uv + dx, 0.0).rgb);
            float3 b2 = ToLinear(usePrev ? uPrevTex.SampleLevel(uLinear, uv - dx * 2.0, 0.0).rgb
                                         : uFrameTex.SampleLevel(uLinear, uv - dx * 2.0, 0.0).rgb)
                      + ToLinear(usePrev ? uPrevTex.SampleLevel(uLinear, uv + dx * 2.0, 0.0).rgb
                                         : uFrameTex.SampleLevel(uLinear, uv + dx * 2.0, 0.0).rgb);
            float w0 = 1.0;
            float w1 = Gaus(1.0, -1.5);
            float w2 = Gaus(2.0, -1.5);
            float3 bloom = (center * w0 + b1 * w1 + b2 * w2) / (w0 + 2.0 * (w1 + w2));
            lin += bloom * uBloomStrength;
        }
    } else {
        lin = Tri(usePrev, uv, texRes, hardScan);
        if (uBloomStrength > 0.001) {
            lin += Bloom1x(usePrev, uv, texRes) * uBloomStrength;
        }
    }

    lin *= Mask(glassPos);
    lin *= max(uCrtBrightness, 0.01);
    return saturate(ToSrgb(lin));
}

float4 PSMain(VSOut inp) : SV_Target {
    float2 logSize = max(uLogicalSize, float2(1.0, 1.0));
    float2 fw = max(fwidth(inp.uv * logSize), float2(1e-4, 1e-4));
    float2 glassPos = floor(inp.pos.xy);
    float2 baseUv = (uCrtMode == 0) ? inp.uv : WarpUV(inp.uv, uCrtCurvature);
    if (uCrtMode != 0 && (baseUv.x < 0.0 || baseUv.x > 1.0 || baseUv.y < 0.0 || baseUv.y > 1.0)) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float2 uv = clamp(baseUv + uSubPixelOffset / logSize, 0.0, 1.0);
    float scanBlend = saturate(uScanlineStrength / 0.35);
    float hardScan = (uScanlineStrength <= 0.35)
        ? -8.0
        : lerp(-8.0, -14.0, saturate((uScanlineStrength - 0.35) / 0.65));

    float3 col = (uInterpMode == 2 && uHasPrevTex != 0 && uTemporalAlpha < 0.999)
        ? lerp(SamplePresentColor(true, uv, fw, hardScan, scanBlend, glassPos),
               SamplePresentColor(false, uv, fw, hardScan, scanBlend, glassPos),
               saturate(uTemporalAlpha))
        : SamplePresentColor(false, uv, fw, hardScan, scanBlend, glassPos);
    if (uHasFgTex != 0) {
        float4 fg = uFgTex.SampleLevel(uPoint, baseUv, 0.0);
        if (fg.a > 0.5) {
            if (uCrtMode == 0) {
                col = fg.rgb;
            } else {
                float3 fgLin = ToLinear(fg.rgb);
                if (uScanlineStrength > 0.001) {
                    float dstY = Dist(baseUv, logSize).y;
                    float w = Gaus(dstY, hardScan) + 0.35 * (Gaus(dstY - 1.0, hardScan) + Gaus(dstY + 1.0, hardScan));
                    fgLin *= lerp(1.0, w, scanBlend);
                }
                col = saturate(ToSrgb(fgLin * Mask(glassPos) * max(uCrtBrightness, 0.01)));
            }
        }
    }
    return float4(col, 1.0);
}

float4 PSSubtitleMain(VSOut inp) : SV_Target {
    return uFrameTex.Sample(uLinear, inp.uv);
}
)HLSL";

std::string join_path(const std::string& dirUtf8, const std::string& fileName) {
    std::string out = dirUtf8;
    if (!out.empty() && out.back() != '\\' && out.back() != '/') {
        out.push_back('\\');
    }
    out.append(fileName);
    return out;
}

double sample_bgra_luma01(const uint8_t* px, int width, int x, int y) {
    const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
    return (0.114 * px[off + 0u] + 0.587 * px[off + 1u] + 0.299 * px[off + 2u]) / 255.0;
}

bool detect_uniform_fade(
    const uint8_t* prevPixels,
    const uint8_t* currPixels,
    int width,
    int height) {
    const int stepX = std::max(1, width / 64);
    const int stepY = std::max(1, height / 48);

    size_t total = 0u;
    size_t active = 0u;
    size_t incCount = 0u;
    size_t decCount = 0u;
    double sumP = 0.0, sumC = 0.0, sumAllAbs = 0.0, sumActAbs = 0.0;

    for (int y = 0; y < height; y += stepY) {
        for (int x = 0; x < width; x += stepX) {
            const double p = sample_bgra_luma01(prevPixels, width, x, y);
            const double c = sample_bgra_luma01(currPixels, width, x, y);
            const double d = c - p;
            sumAllAbs += std::abs(d);
            ++total;
            if (p > 0.02 || c > 0.02) {
                sumP += p;
                sumC += c;
                sumActAbs += std::abs(d);
                if (d > 0.002) ++incCount;
                else if (d < -0.002) ++decCount;
                ++active;
            }
        }
    }
    if (total == 0u || active < 64u) return false;
    const double meanAll = sumAllAbs / static_cast<double>(total);
    const double meanAct = sumActAbs / static_cast<double>(active);
    if (meanAct < 0.006 || meanAct > 0.28 || meanAll > 0.28) return false;
    const double domFrac = static_cast<double>(std::max(incCount, decCount)) / static_cast<double>(active);
    if (domFrac < 0.90) return false;

    const double meanP = sumP / static_cast<double>(active);
    const double meanC = sumC / static_cast<double>(active);
    double varP = 0.0, covPC = 0.0;
    for (int y = 0; y < height; y += stepY) {
        for (int x = 0; x < width; x += stepX) {
            const double p = sample_bgra_luma01(prevPixels, width, x, y);
            const double c = sample_bgra_luma01(currPixels, width, x, y);
            if (p > 0.02 || c > 0.02) {
                const double dp = p - meanP;
                varP += dp * dp;
                covPC += dp * (c - meanC);
            }
        }
    }
    double scale = 1.0;
    double bias = meanC - meanP;
    if (varP > 1e-4) {
        scale = std::clamp(covPC / varP, 0.0, 2.5);
        bias = meanC - scale * meanP;
    }
    if (bias < -0.35 || bias > 0.35) return false;

    size_t lowResid = 0u;
    double residSum = 0.0;
    for (int y = 0; y < height; y += stepY) {
        for (int x = 0; x < width; x += stepX) {
            const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
            const double p = (0.114 * prevPixels[off] + 0.587 * prevPixels[off + 1u] + 0.299 * prevPixels[off + 2u]) / 255.0;
            const double c = (0.114 * currPixels[off] + 0.587 * currPixels[off + 1u] + 0.299 * currPixels[off + 2u]) / 255.0;
            if (p > 0.02 || c > 0.02) {
                const double pred = scale * p + bias;
                const double lr = std::abs(c - pred);
                const double br = std::abs(currPixels[off + 0u] / 255.0 - (scale * (prevPixels[off + 0u] / 255.0) + bias));
                const double gr = std::abs(currPixels[off + 1u] / 255.0 - (scale * (prevPixels[off + 1u] / 255.0) + bias));
                const double rr = std::abs(currPixels[off + 2u] / 255.0 - (scale * (prevPixels[off + 2u] / 255.0) + bias));
                residSum += lr;
                if (lr <= 0.035 && std::max({rr, gr, br}) <= 0.055) {
                    ++lowResid;
                }
            }
        }
    }
    const double meanResid = residSum / static_cast<double>(active);
    const double lowResidFrac = static_cast<double>(lowResid) / static_cast<double>(active);
    return meanResid <= 0.035 && lowResidFrac >= 0.90;
}

int query_monitor_refresh_hz(HWND hwnd) {
    if (hwnd) {
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            DEVMODEW dm{};
            dm.dmSize = sizeof(dm);
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) &&
                dm.dmDisplayFrequency >= 24u && dm.dmDisplayFrequency <= 500u) {
                return static_cast<int>(dm.dmDisplayFrequency);
            }
        }
    }
    return 60;
}

struct HighResTimer {
    HANDLE handle = nullptr;
    HighResTimer() {
        handle = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!handle) {
            handle = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        }
    }
    ~HighResTimer() {
        if (handle) CloseHandle(handle);
    }
    void wait_until(std::chrono::steady_clock::time_point deadline, HANDLE stopEvent) const {
        const auto now = std::chrono::steady_clock::now();
        if (deadline <= now) return;
        const auto rem100ns = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count() / 100;
        if (rem100ns <= 0) return;
        if (!handle) {
            const DWORD ms = static_cast<DWORD>(std::max<int64_t>(1, (rem100ns + 9999) / 10000));
            if (stopEvent) WaitForSingleObject(stopEvent, ms);
            else Sleep(ms);
            return;
        }
        LARGE_INTEGER due{};
        due.QuadPart = -rem100ns;
        if (!SetWaitableTimer(handle, &due, 0, nullptr, nullptr, FALSE)) {
            const DWORD ms = static_cast<DWORD>(std::max<int64_t>(1, (rem100ns + 9999) / 10000));
            if (stopEvent) WaitForSingleObject(stopEvent, ms);
            else Sleep(ms);
            return;
        }
        if (stopEvent) {
            HANDLE waits[2] = {stopEvent, handle};
            WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        } else {
            WaitForSingleObject(handle, INFINITE);
        }
    }
};

} // namespace

float compute_coarse_luma_diff(
    const uint8_t* prevBgra8,
    const uint8_t* currBgra8,
    int width,
    int height,
    int strideBytes) {
    if (!prevBgra8 || !currBgra8 || width <= 0 || height <= 0) return 1.0f;
    const int stride = (strideBytes > 0) ? strideBytes : (width * 4);
    const int stepX = std::max(1, width / 64);
    const int stepY = std::max(1, height / 48);
    double sum = 0.0;
    size_t count = 0u;
    for (int y = 0; y < height; y += stepY) {
        const uint8_t* pRow = prevBgra8 + static_cast<size_t>(y) * static_cast<size_t>(stride);
        const uint8_t* cRow = currBgra8 + static_cast<size_t>(y) * static_cast<size_t>(stride);
        for (int x = 0; x < width; x += stepX) {
            const size_t off = static_cast<size_t>(x) * 4u;
            const double pLuma = (0.114 * pRow[off] + 0.587 * pRow[off + 1u] + 0.299 * pRow[off + 2u]) / 255.0;
            const double cLuma = (0.114 * cRow[off] + 0.587 * cRow[off + 1u] + 0.299 * cRow[off + 2u]) / 255.0;
            sum += std::abs(cLuma - pLuma);
            ++count;
        }
    }
    return (count > 0u) ? static_cast<float>(sum / static_cast<double>(count)) : 0.0f;
}

D3D11Presenter::~D3D11Presenter() {
    shutdown();
}

bool D3D11Presenter::create_device_and_shaders() {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
        &m_device, nullptr, &m_ctx);
    m_isWarp = false;
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
            levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
            &m_device, nullptr, &m_ctx);
        m_isWarp = true;
    }
    if (FAILED(hr)) {
        m_lastError = "D3D11CreateDevice failed (hardware and WARP)";
        return false;
    }

    auto compile_shader = [&](const char* entry, const char* target, Microsoft::WRL::ComPtr<ID3DBlob>& outBlob) -> bool {
        Microsoft::WRL::ComPtr<ID3DBlob> errBlob;
        const HRESULT chr = D3DCompile(
            kShaderSource, std::strlen(kShaderSource), "hsj_crt.hlsl",
            nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
            &outBlob, &errBlob);
        if (FAILED(chr)) {
            m_lastError = errBlob
                              ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize())
                              : (std::string("Shader compilation failed: ") + entry);
            return false;
        }
        return true;
    };

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob, hdVsBlob, hdPsBlob, subPsBlob;
    if (!compile_shader("VSMain", "vs_4_0", vsBlob) ||
        !compile_shader("PSMain", "ps_4_0", psBlob) ||
        !compile_shader("VSHdQuadMain", "vs_4_0", hdVsBlob) ||
        !compile_shader("PSHdOverlayMain", "ps_4_0", hdPsBlob) ||
        !compile_shader("PSSubtitleMain", "ps_4_0", subPsBlob)) {
        return false;
    }

    if (FAILED(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs)) ||
        FAILED(m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps)) ||
        FAILED(m_device->CreateVertexShader(hdVsBlob->GetBufferPointer(), hdVsBlob->GetBufferSize(), nullptr, &m_hdVs)) ||
        FAILED(m_device->CreatePixelShader(hdPsBlob->GetBufferPointer(), hdPsBlob->GetBufferSize(), nullptr, &m_hdPs)) ||
        FAILED(m_device->CreatePixelShader(subPsBlob->GetBufferPointer(), subPsBlob->GetBufferSize(), nullptr, &m_subPs))) {
        m_lastError = "CreateVertexShader/CreatePixelShader failed";
        return false;
    }

    D3D11_BLEND_DESC blendDesc{};
    blendDesc.RenderTarget[0].BlendEnable = TRUE;
    blendDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blendDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blendDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blendDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blendDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(m_device->CreateBlendState(&blendDesc, &m_alphaBlend))) {
        m_lastError = "CreateBlendState failed";
        return false;
    }

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(PresentCB);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_device->CreateBuffer(&cbDesc, nullptr, &m_cb))) {
        m_lastError = "CreateBuffer(PresentCB) failed";
        return false;
    }

    D3D11_BUFFER_DESC hdCbDesc = cbDesc;
    hdCbDesc.ByteWidth = sizeof(HdOverlayCB);
    if (FAILED(m_device->CreateBuffer(&hdCbDesc, nullptr, &m_hdCb))) {
        m_lastError = "CreateBuffer(HdOverlayCB) failed";
        return false;
    }

    D3D11_SAMPLER_DESC sampDesc{};
    sampDesc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampDesc.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(m_device->CreateSamplerState(&sampDesc, &m_sampler))) {
        m_lastError = "CreateSamplerState failed";
        return false;
    }

    D3D11_SAMPLER_DESC ptDesc = sampDesc;
    ptDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(m_device->CreateSamplerState(&ptDesc, &m_pointSampler))) {
        m_lastError = "CreateSamplerState(point) failed";
        return false;
    }

    return true;
}

bool D3D11Presenter::ensure_source_texture(int srcW, int srcH) {
    if (m_srcTex && m_prevSrcTex && m_fgTex && m_srcTexW == srcW && m_srcTexH == srcH) return true;
    m_srcSrv.Reset();
    m_srcTex.Reset();
    m_prevSrcSrv.Reset();
    m_prevSrcTex.Reset();
    m_fgSrv.Reset();
    m_fgTex.Reset();
    m_srcTexW = 0;
    m_srcTexH = 0;
    m_hasPrevSrc = false;
    m_currIsHd4x = false;
    m_prevIsHd4x = false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(srcW);
    td.Height = static_cast<UINT>(srcH);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_srcTex)) ||
        FAILED(m_device->CreateShaderResourceView(m_srcTex.Get(), nullptr, &m_srcSrv)) ||
        FAILED(m_device->CreateTexture2D(&td, nullptr, &m_prevSrcTex)) ||
        FAILED(m_device->CreateShaderResourceView(m_prevSrcTex.Get(), nullptr, &m_prevSrcSrv)) ||
        FAILED(m_device->CreateTexture2D(&td, nullptr, &m_fgTex)) ||
        FAILED(m_device->CreateShaderResourceView(m_fgTex.Get(), nullptr, &m_fgSrv))) {
        m_srcSrv.Reset();
        m_srcTex.Reset();
        m_prevSrcSrv.Reset();
        m_prevSrcTex.Reset();
        m_fgSrv.Reset();
        m_fgTex.Reset();
        m_lastError = "Failed to create dynamic BGRA8 source textures";
        return false;
    }
    m_srcTexW = srcW;
    m_srcTexH = srcH;
    return true;
}

bool D3D11Presenter::upload_dynamic_bgra8(ID3D11Texture2D* tex, const uint8_t* bgra8, int width, int height) {
    if (!tex || !bgra8 || width <= 0 || height <= 0) return false;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    const size_t rowBytes = static_cast<size_t>(width) * 4u;
    for (int y = 0; y < height; ++y) {
        std::memcpy(
            static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
            bgra8 + static_cast<size_t>(y) * rowBytes,
            rowBytes);
    }
    m_ctx->Unmap(tex, 0);
    return true;
}

bool D3D11Presenter::ensure_composite_target(int compW, int compH) {
    if (compW <= 0 || compH <= 0 || compW > kMaxD3D11TextureDim || compH > kMaxD3D11TextureDim) {
        return false;
    }
    if (m_compTex && m_prevCompTex && m_compW == compW && m_compH == compH) return true;
    m_compSrv.Reset();
    m_compRtv.Reset();
    m_compTex.Reset();
    m_prevCompSrv.Reset();
    m_prevCompRtv.Reset();
    m_prevCompTex.Reset();
    m_compW = 0;
    m_compH = 0;
    m_currIsHd4x = false;
    m_prevIsHd4x = false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(compW);
    td.Height = static_cast<UINT>(compH);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_compTex)) ||
        FAILED(m_device->CreateRenderTargetView(m_compTex.Get(), nullptr, &m_compRtv)) ||
        FAILED(m_device->CreateShaderResourceView(m_compTex.Get(), nullptr, &m_compSrv)) ||
        FAILED(m_device->CreateTexture2D(&td, nullptr, &m_prevCompTex)) ||
        FAILED(m_device->CreateRenderTargetView(m_prevCompTex.Get(), nullptr, &m_prevCompRtv)) ||
        FAILED(m_device->CreateShaderResourceView(m_prevCompTex.Get(), nullptr, &m_prevCompSrv))) {
        m_compSrv.Reset();
        m_compRtv.Reset();
        m_compTex.Reset();
        m_prevCompSrv.Reset();
        m_prevCompRtv.Reset();
        m_prevCompTex.Reset();
        m_lastError = "Failed to create 4x HD composite render targets";
        return false;
    }
    m_compW = compW;
    m_compH = compH;
    return true;
}

D3D11Presenter::CachedGpuHdPic* D3D11Presenter::get_or_upload_hd_pic(const HdPictureData& pic) {
    if (pic.width1x <= 0 || pic.height1x <= 0 || pic.width4x <= 0 || pic.height4x <= 0) return nullptr;
    // Hard guard against exceeding D3D11's 16384 px texture limit (all tiles must be <= 4096 px).
    if (pic.width4x > kMaxHdTileDim4x || pic.height4x > kMaxHdTileDim4x ||
        pic.width1x > kMaxHdTileDim4x || pic.height1x > kMaxHdTileDim4x) {
        return nullptr;
    }
    const size_t bytes4x = static_cast<size_t>(pic.width4x) * static_cast<size_t>(pic.height4x) * 4u;
    const size_t bytes1x = static_cast<size_t>(pic.width1x) * static_cast<size_t>(pic.height1x) * 4u;
    if (pic.rgba4x.size() < bytes4x || pic.refRgba1x.size() < bytes1x) return nullptr;

    auto it = m_gpuHdCache.find(pic.cacheKey);
    if (it != m_gpuHdCache.end()) {
        return &it->second;
    }
    const size_t totalBytes = bytes4x + bytes1x;
    if (m_gpuHdCacheBytes + totalBytes > kMaxGpuHdCacheBytes || m_gpuHdCache.size() >= 64u) {
        m_gpuHdCache.clear();
        m_gpuHdCacheBytes = 0;
    }

    CachedGpuHdPic entry{};
    entry.gpuBytes = totalBytes;

    D3D11_TEXTURE2D_DESC td{};
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    td.Width = static_cast<UINT>(pic.width4x);
    td.Height = static_cast<UINT>(pic.height4x);
    D3D11_SUBRESOURCE_DATA init4x{};
    init4x.pSysMem = pic.rgba4x.data();
    init4x.SysMemPitch = static_cast<UINT>(pic.width4x * 4);
    if (FAILED(m_device->CreateTexture2D(&td, &init4x, &entry.hdTex)) ||
        FAILED(m_device->CreateShaderResourceView(entry.hdTex.Get(), nullptr, &entry.hdSrv))) {
        return nullptr;
    }

    td.Width = static_cast<UINT>(pic.width1x);
    td.Height = static_cast<UINT>(pic.height1x);
    D3D11_SUBRESOURCE_DATA init1x{};
    init1x.pSysMem = pic.refRgba1x.data();
    init1x.SysMemPitch = static_cast<UINT>(pic.width1x * 4);
    if (FAILED(m_device->CreateTexture2D(&td, &init1x, &entry.refTex)) ||
        FAILED(m_device->CreateShaderResourceView(entry.refTex.Get(), nullptr, &entry.refSrv))) {
        return nullptr;
    }

    m_gpuHdCacheBytes += totalBytes;
    auto [inserted, _] = m_gpuHdCache.emplace(pic.cacheKey, std::move(entry));
    return &inserted->second;
}

bool D3D11Presenter::compose_hd_quads(int srcW, int srcH, ID3D11ShaderResourceView* base1xSrv, const std::vector<HdQuadDraw>& quads) {
    if (quads.empty() || !base1xSrv || !m_hdVs || !m_hdPs || !m_hdCb || !m_pointSampler) return false;
    const int compW = srcW * 4;
    const int compH = srcH * 4;
    if (!ensure_composite_target(compW, compH)) return false;

    // Pass 1: Blit crisp unmodified 1x framebuffer into 4x composite target (every 1x pixel becomes an exact 4x4 block).
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    auto* cb = static_cast<PresentCB*>(mapped.pData);
    cb->srcW = static_cast<float>(srcW);
    cb->srcH = static_cast<float>(srcH);
    cb->crtMode = 0;
    cb->scanlineStrength = 0.0f;
    cb->maskStrength = 0.0f;
    cb->bloomStrength = 0.0f;
    cb->logicalW = static_cast<float>(srcW);
    cb->logicalH = static_cast<float>(srcH);
    cb->isHd4x = 0;
    cb->prevIsHd4x = 0;
    cb->temporalAlpha = 1.0f;
    cb->hasPrevTex = 0;
    cb->subPixelOffsetX = 0.0f;
    cb->subPixelOffsetY = 0.0f;
    cb->interpMode = 0;
    cb->crtSharpness = 3.0f;
    cb->crtCurvature = 0.0f;
    cb->crtBrightness = 1.0f;
    cb->hasFgTex = 0;
    cb->pad1 = 0.0f;
    m_ctx->Unmap(m_cb.Get(), 0);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(compW);
    vp.Height = static_cast<float>(compH);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtvs[1] = {m_compRtv.Get()};
    ID3D11Buffer* cbs[1] = {m_cb.Get()};
    ID3D11ShaderResourceView* srvs1[1] = {base1xSrv};
    ID3D11SamplerState* samps[2] = {m_sampler.Get(), m_pointSampler.Get()};

    m_ctx->OMSetRenderTargets(1, rtvs, nullptr);
    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    m_ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, cbs);
    m_ctx->PSSetShaderResources(0, 1, srvs1);
    m_ctx->PSSetSamplers(0, 2, samps);
    m_ctx->Draw(3, 0);

    // Pass 2: Composite Bucket-B 4x HD quads in painter's order, masking out any 1x pixel overwritten
    // by Bucket-C pixel-art sprites, VWF Font24 text, dialogue frames, or cursors.
    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    m_ctx->OMSetBlendState(m_alphaBlend.Get(), blendFactor, 0xFFFFFFFFu);
    m_ctx->VSSetShader(m_hdVs.Get(), nullptr, 0);
    m_ctx->PSSetShader(m_hdPs.Get(), nullptr, 0);
    ID3D11Buffer* hdCbs[1] = {m_hdCb.Get()};
    m_ctx->VSSetConstantBuffers(1, 1, hdCbs);
    m_ctx->PSSetConstantBuffers(1, 1, hdCbs);
    m_ctx->PSSetSamplers(0, 2, samps);

    bool drewAny = false;
    for (const auto& q : quads) {
        if (!q.pic || q.srcX < 0 || q.srcY < 0) continue;
        CachedGpuHdPic* gpuPic = get_or_upload_hd_pic(*q.pic);
        if (!gpuPic) continue;

        const int effW = (q.clipW > 0) ? std::min(q.clipW, q.pic->width1x - q.srcX) : (q.pic->width1x - q.srcX);
        const int effH = (q.clipH > 0) ? std::min(q.clipH, q.pic->height1x - q.srcY) : (q.pic->height1x - q.srcY);
        if (effW <= 0 || effH <= 0) continue;

        D3D11_MAPPED_SUBRESOURCE hmap{};
        if (FAILED(m_ctx->Map(m_hdCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &hmap))) continue;
        auto* hcb = static_cast<HdOverlayCB*>(hmap.pData);
        hcb->srcW = static_cast<float>(srcW);
        hcb->srcH = static_cast<float>(srcH);
        hcb->dstX = static_cast<float>(q.dstX);
        hcb->dstY = static_cast<float>(q.dstY);
        hcb->quadW = static_cast<float>(effW);
        hcb->quadH = static_cast<float>(effH);
        hcb->srcX = static_cast<float>(q.srcX);
        hcb->srcY = static_cast<float>(q.srcY);
        hcb->picW = static_cast<float>(q.pic->width1x);
        hcb->picH = static_cast<float>(q.pic->height1x);
        hcb->fadeScale = std::clamp(q.fadeScale, 0.0f, 1.0f);
        hcb->tolerance = q.exactOnly ? 0.006f : 0.055f;
        hcb->flipX = q.flipX ? 1 : 0;
        hcb->pad0 = hcb->pad1 = hcb->pad2 = 0;
        m_ctx->Unmap(m_hdCb.Get(), 0);

        ID3D11ShaderResourceView* hdSrvs[3] = {base1xSrv, gpuPic->hdSrv.Get(), gpuPic->refSrv.Get()};
        m_ctx->PSSetShaderResources(0, 3, hdSrvs);
        m_ctx->Draw(6, 0);
        drewAny = true;
    }

    ID3D11ShaderResourceView* nullSrvs[3] = {nullptr, nullptr, nullptr};
    m_ctx->PSSetShaderResources(0, 3, nullSrvs);
    m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    return drewAny;
}

bool D3D11Presenter::ensure_subtitle_texture(const std::string& subtitleUtf8, bool maskBottomBar) {
    if (subtitleUtf8.empty()) return false;
    if (m_subSrv && m_cachedSubText == subtitleUtf8 && m_cachedSubMask == maskBottomBar) {
        return true;
    }

    constexpr int kSubW = 1440;
    const int kSubH = maskBottomBar ? 302 : 216; // Matches barFrac 0.28 / 0.20 at 1440x1080 -> 1:1 pixel aspect
    std::vector<uint8_t> rgba;
    if (!rasterize_subtitle_rgba8(subtitleUtf8, maskBottomBar, kSubW, kSubH, rgba)) {
        return false;
    }

    m_subSrv.Reset();
    m_subTex.Reset();

    D3D11_TEXTURE2D_DESC td{};
    td.Width = kSubW;
    td.Height = kSubH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba.data();
    init.SysMemPitch = kSubW * 4u;
    if (FAILED(m_device->CreateTexture2D(&td, &init, &m_subTex)) ||
        FAILED(m_device->CreateShaderResourceView(m_subTex.Get(), nullptr, &m_subSrv))) {
        return false;
    }

    m_cachedSubText = subtitleUtf8;
    m_cachedSubMask = maskBottomBar;
    return true;
}

bool D3D11Presenter::ensure_menu_texture(const OverlayGpuSnapshot& snap) {
    if (!snap.visible || snap.texW <= 0 || snap.texH <= 0 || !snap.bgra8 ||
        snap.bgra8->size() < static_cast<size_t>(snap.texW) * static_cast<size_t>(snap.texH) * 4u) {
        return false;
    }
    if (!m_menuTex || !m_menuSrv || m_menuTexW != snap.texW || m_menuTexH != snap.texH) {
        m_menuSrv.Reset();
        m_menuTex.Reset();
        m_menuTexW = 0;
        m_menuTexH = 0;
        m_uploadedMenuGen = 0;

        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(snap.texW);
        td.Height = static_cast<UINT>(snap.texH);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_menuTex)) ||
            FAILED(m_device->CreateShaderResourceView(m_menuTex.Get(), nullptr, &m_menuSrv))) {
            m_menuSrv.Reset();
            m_menuTex.Reset();
            return false;
        }
        m_menuTexW = snap.texW;
        m_menuTexH = snap.texH;
    }

    if (m_uploadedMenuGen != snap.generation) {
        if (!upload_dynamic_bgra8(m_menuTex.Get(), snap.bgra8->data(), snap.texW, snap.texH)) {
            return false;
        }
        m_uploadedMenuGen = snap.generation;
    }
    return true;
}

bool D3D11Presenter::ensure_staging_texture(int outW, int outH) {
    if (m_stagingTex && m_stagingW == outW && m_stagingH == outH) return true;
    m_stagingTex.Reset();
    m_stagingW = 0;
    m_stagingH = 0;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(outW);
    td.Height = static_cast<UINT>(outH);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_stagingTex))) {
        m_lastError = "Failed to create staging readback texture";
        return false;
    }
    m_stagingW = outW;
    m_stagingH = outH;
    return true;
}

bool D3D11Presenter::create_swapchain_rtv() {
    m_rtv.Reset();
    Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuf;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf)))) {
        m_lastError = "SwapChain->GetBuffer failed";
        return false;
    }
    if (FAILED(m_device->CreateRenderTargetView(backBuf.Get(), nullptr, &m_rtv))) {
        m_lastError = "CreateRenderTargetView(backBuffer) failed";
        return false;
    }
    return true;
}

bool D3D11Presenter::create_offscreen_targets(int outW, int outH) {
    m_rtv.Reset();
    m_offscreenTex.Reset();
    m_stagingTex.Reset();
    m_stagingW = 0;
    m_stagingH = 0;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(outW);
    td.Height = static_cast<UINT>(outH);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;

    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_offscreenTex)) ||
        FAILED(m_device->CreateRenderTargetView(m_offscreenTex.Get(), nullptr, &m_rtv))) {
        m_lastError = "Failed to create offscreen RenderTargetView";
        return false;
    }
    if (!ensure_staging_texture(outW, outH)) {
        return false;
    }
    m_outW.store(outW, std::memory_order_relaxed);
    m_outH.store(outH, std::memory_order_relaxed);
    return true;
}

void D3D11Presenter::reset_gpu_objects() {
    m_gpuHdCache.clear();
    m_gpuHdCacheBytes = 0;
    {
        std::lock_guard<std::mutex> lock(m_menuMutex);
        m_menuSnapshot = OverlayGpuSnapshot{};
    }
    m_submittedMenuGen = 0;
    m_submittedMenuVisible = false;
    m_menuSrv.Reset();
    m_menuTex.Reset();
    m_menuTexW = 0;
    m_menuTexH = 0;
    m_uploadedMenuGen = 0;
    m_subSrv.Reset();
    m_subTex.Reset();
    m_cachedSubText.clear();
    m_cachedSubMask = false;
    m_prevCompSrv.Reset();
    m_prevCompRtv.Reset();
    m_prevCompTex.Reset();
    m_compSrv.Reset();
    m_compRtv.Reset();
    m_compTex.Reset();
    m_compW = 0;
    m_compH = 0;
    m_currIsHd4x = false;
    m_prevIsHd4x = false;
    m_lastCompHdAllowed = true;
    m_fgSrv.Reset();
    m_fgTex.Reset();
    m_prevSrcSrv.Reset();
    m_prevSrcTex.Reset();
    m_srcSrv.Reset();
    m_srcTex.Reset();
    m_srcTexW = 0;
    m_srcTexH = 0;
    m_hasPrevSrc = false;
    m_currIsHd4x = false;
    m_prevIsHd4x = false;
    m_offscreenPrevBgra.clear();
    m_alphaBlend.Reset();
    m_pointSampler.Reset();
    m_sampler.Reset();
    m_hdCb.Reset();
    m_cb.Reset();
    m_subPs.Reset();
    m_hdPs.Reset();
    m_hdVs.Reset();
    m_ps.Reset();
    m_vs.Reset();
    m_stagingTex.Reset();
    m_stagingW = 0;
    m_stagingH = 0;
    m_offscreenTex.Reset();
    m_rtv.Reset();
    m_swapChain.Reset();
    m_ctx.Reset();
    m_device.Reset();
    m_hwnd = nullptr;
    m_hwndThreadId = 0;
    m_headlessOffscreen = false;
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
    if (m_frameReadyEvent) {
        CloseHandle(m_frameReadyEvent);
        m_frameReadyEvent = nullptr;
    }
    if (m_presentReadyEvent) {
        CloseHandle(m_presentReadyEvent);
        m_presentReadyEvent = nullptr;
    }
}

bool D3D11Presenter::init_window(HWND hwnd, const RuntimeConfig& cfg, std::function<void()> onExitAfterDumps) {
    shutdown();
    std::lock_guard<std::mutex> lock(m_gpuMutex);
    m_cfg = cfg;
    m_hwnd = hwnd;
    m_hwndThreadId = hwnd ? GetWindowThreadProcessId(hwnd, nullptr) : 0;
    m_onExitAfterDumps = std::move(onExitAfterDumps);
    m_crtMode.store(static_cast<int>(cfg.crtMode), std::memory_order_relaxed);
    m_motionInterp.store(cfg.motionInterp, std::memory_order_relaxed);
    m_vsync.store(cfg.vsync, std::memory_order_relaxed);
    m_targetPresentHz.store(std::clamp(cfg.targetPresentHz, 20, 240), std::memory_order_relaxed);
    m_hd2dEnabled.store(cfg.hd2d, std::memory_order_relaxed);
    m_fmvSubtitlesEnabled.store(cfg.fmvSubtitles, std::memory_order_relaxed);
    set_crt_params(cfg.scanlineStrength, cfg.maskStrength, cfg.bloomStrength, cfg.crtSharpness, cfg.crtCurvature, cfg.crtBrightness);
    m_resizePending.store(false, std::memory_order_relaxed);
    m_headlessOffscreen = cfg.headless || (hwnd == nullptr);

    {
        std::lock_guard<std::mutex> flock(m_frameMutex);
        m_frameDirty = false;
        m_hasFrame = false;
        m_pendingLogicTick = false;
        m_submittedCount = 0;
        m_scheduledDumps = 0;
        m_pendingDumpCount = 0;
        m_nextDumpIndex = 0;
        m_writtenDumps.store(0, std::memory_order_relaxed);
        m_manifestFrames.clear();
        m_latestSubtitle.clear();
        m_latestSubMask = false;
        m_latestSubPixelX = 0.0f;
        m_latestSubPixelY = 0.0f;
        m_latestFgBgra.clear();
        m_latestHdQuads.clear();
    }

    int initW = std::max(640, cfg.windowWidth);
    int initH = std::max(480, cfg.windowHeight);
    if (!m_headlessOffscreen && hwnd) {
        RECT rc{};
        if (GetClientRect(hwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
            initW = rc.right - rc.left;
            initH = rc.bottom - rc.top;
        }
    }
    m_outW.store(initW, std::memory_order_relaxed);
    m_outH.store(initH, std::memory_order_relaxed);
    m_pendingOutW.store(initW, std::memory_order_relaxed);
    m_pendingOutH.store(initH, std::memory_order_relaxed);

    if (!create_device_and_shaders()) {
        reset_gpu_objects();
        return false;
    }

    if (m_headlessOffscreen) {
        if (!create_offscreen_targets(initW, initH)) {
            reset_gpu_objects();
            return false;
        }
    } else {
        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        Microsoft::WRL::ComPtr<IDXGIFactory2> factory;
        if (FAILED(m_device.As(&dxgiDev)) ||
            FAILED(dxgiDev->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
            m_lastError = "Failed to acquire IDXGIFactory2";
            reset_gpu_objects();
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = static_cast<UINT>(initW);
        scDesc.Height = static_cast<UINT>(initH);
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.SampleDesc.Count = 1;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 2;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.Scaling = DXGI_SCALING_STRETCH;

        HRESULT hr = factory->CreateSwapChainForHwnd(m_device.Get(), hwnd, &scDesc, nullptr, nullptr, &m_swapChain);
        if (FAILED(hr)) {
            scDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
            scDesc.BufferCount = 1;
            hr = factory->CreateSwapChainForHwnd(m_device.Get(), hwnd, &scDesc, nullptr, nullptr, &m_swapChain);
            if (FAILED(hr)) {
                m_lastError = "CreateSwapChainForHwnd failed";
                reset_gpu_objects();
                return false;
            }
        }
        factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

        if (!create_swapchain_rtv()) {
            reset_gpu_objects();
            return false;
        }
    }

    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_frameReadyEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_presentReadyEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_running.store(true, std::memory_order_release);
    m_presentThread = std::thread(&D3D11Presenter::present_thread_main, this);
    return true;
}

bool D3D11Presenter::init_offscreen(int outW, int outH, const RuntimeConfig& cfg) {
    shutdown();
    std::lock_guard<std::mutex> lock(m_gpuMutex);
    m_cfg = cfg;
    m_hwnd = nullptr;
    m_hwndThreadId = 0;
    m_headlessOffscreen = true;
    m_crtMode.store(static_cast<int>(cfg.crtMode), std::memory_order_relaxed);
    m_motionInterp.store(cfg.motionInterp, std::memory_order_relaxed);
    m_vsync.store(cfg.vsync, std::memory_order_relaxed);
    m_targetPresentHz.store(std::clamp(cfg.targetPresentHz, 20, 240), std::memory_order_relaxed);
    m_hd2dEnabled.store(cfg.hd2d, std::memory_order_relaxed);
    m_fmvSubtitlesEnabled.store(cfg.fmvSubtitles, std::memory_order_relaxed);
    set_crt_params(cfg.scanlineStrength, cfg.maskStrength, cfg.bloomStrength, cfg.crtSharpness, cfg.crtCurvature, cfg.crtBrightness);
    m_hasPrevSrc = false;
    m_offscreenPrevBgra.clear();

    if (!create_device_and_shaders()) {
        reset_gpu_objects();
        return false;
    }
    if (!create_offscreen_targets(outW, outH)) {
        reset_gpu_objects();
        return false;
    }
    return true;
}

void D3D11Presenter::request_stop() {
    m_running.store(false, std::memory_order_release);
    if (m_stopEvent) {
        SetEvent(m_stopEvent);
    }
}

void D3D11Presenter::shutdown() {
    request_stop();
    bool threadExited = true;
    if (m_presentThread.joinable()) {
        if (m_hwndThreadId != 0 && GetCurrentThreadId() == m_hwndThreadId) {
            HANDLE hThread = reinterpret_cast<HANDLE>(m_presentThread.native_handle());
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            threadExited = false;
            for (;;) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= deadline) break;
                const DWORD remMs = static_cast<DWORD>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
                const DWORD waitRes = MsgWaitForMultipleObjects(1, &hThread, FALSE, remMs, QS_SENDMESSAGE);
                if (waitRes == WAIT_OBJECT_0) {
                    threadExited = true;
                    break;
                }
                if (waitRes == WAIT_OBJECT_0 + 1) {
                    MSG msg{};
                    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
                    continue;
                }
                break;
            }
            if (threadExited) {
                m_presentThread.join();
            } else {
                // shortcut: if a driver hangs inside Present() >2s during teardown, detach to avoid freezing UI.
                m_presentThread.detach();
            }
        } else {
            m_presentThread.join();
        }
    }
    if (!threadExited) return;
    std::lock_guard<std::mutex> lock(m_gpuMutex);
    reset_gpu_objects();
}

void D3D11Presenter::submit_frame_bgra8(
    const uint8_t* bgra8,
    int width,
    int height,
    const std::string* subtitleUtf8,
    bool maskSubtitleBar,
    const std::vector<HdQuadDraw>* hdQuads,
    bool isNewLogicTick,
    float subPixelOffsetX,
    float subPixelOffsetY,
    const uint8_t* fgBgra8) {
    if (!bgra8 || width <= 0 || height <= 0) return;

    {
        std::lock_guard<std::mutex> lock(m_frameMutex);
        const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        m_latestBgra.resize(bytes);
        std::memcpy(m_latestBgra.data(), bgra8, bytes);
        if (fgBgra8) {
            m_latestFgBgra.resize(bytes);
            std::memcpy(m_latestFgBgra.data(), fgBgra8, bytes);
        } else {
            m_latestFgBgra.clear();
        }
        m_latestW.store(width, std::memory_order_relaxed);
        m_latestH.store(height, std::memory_order_relaxed);
        if (subtitleUtf8) {
            m_latestSubtitle = *subtitleUtf8;
            m_latestSubMask = maskSubtitleBar;
        } else {
            m_latestSubtitle.clear();
            m_latestSubMask = false;
        }
        if (hdQuads) {
            m_latestHdQuads = *hdQuads;
        } else {
            m_latestHdQuads.clear();
        }
        m_latestSubPixelX = subPixelOffsetX;
        m_latestSubPixelY = subPixelOffsetY;
        m_frameDirty = true;
        m_hasFrame = true;
        if (isNewLogicTick) {
            m_pendingLogicTick = true;
        }
        ++m_submittedCount;

        const int dumpCap = (m_cfg.qaExitAfterDumps > 0)
                                ? std::max(m_cfg.qaDumpMaxFrames, m_cfg.qaExitAfterDumps)
                                : m_cfg.qaDumpMaxFrames;
        if (!m_cfg.qaDumpDir.empty() &&
            m_scheduledDumps < dumpCap &&
            (m_submittedCount % static_cast<uint64_t>(std::max(1, m_cfg.qaDumpEveryN))) == 0) {
            ++m_pendingDumpCount;
            ++m_scheduledDumps;
        }
    }
    if (m_frameReadyEvent) {
        SetEvent(m_frameReadyEvent);
    }
}

void D3D11Presenter::resize(int outW, int outH) {
    if (outW <= 0 || outH <= 0 || m_headlessOffscreen) return;
    m_outW.store(outW, std::memory_order_relaxed);
    m_outH.store(outH, std::memory_order_relaxed);
    m_pendingOutW.store(outW, std::memory_order_relaxed);
    m_pendingOutH.store(outH, std::memory_order_relaxed);
    m_resizePending.store(true, std::memory_order_release);
}

void D3D11Presenter::apply_swapchain_resize(int outW, int outH) {
    if (!m_swapChain || outW <= 0 || outH <= 0) return;
    m_rtv.Reset();
    m_stagingTex.Reset();
    m_stagingW = 0;
    m_stagingH = 0;
    m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    if (SUCCEEDED(m_swapChain->ResizeBuffers(0, static_cast<UINT>(outW), static_cast<UINT>(outH), DXGI_FORMAT_UNKNOWN, 0))) {
        create_swapchain_rtv();
    }
}

bool D3D11Presenter::capture_target_bgra8(ID3D11Texture2D* tex, int outW, int outH, std::vector<uint8_t>& outBgra8) {
    if (!tex || outW <= 0 || outH <= 0) return false;
    if (!ensure_staging_texture(outW, outH)) return false;

    m_ctx->CopyResource(m_stagingTex.Get(), tex);

    D3D11_MAPPED_SUBRESOURCE rb{};
    if (FAILED(m_ctx->Map(m_stagingTex.Get(), 0, D3D11_MAP_READ, 0, &rb))) return false;

    const size_t outRowBytes = static_cast<size_t>(outW) * 4u;
    outBgra8.resize(outRowBytes * static_cast<size_t>(outH));
    for (int y = 0; y < outH; ++y) {
        std::memcpy(
            outBgra8.data() + static_cast<size_t>(y) * outRowBytes,
            static_cast<const uint8_t*>(rb.pData) + static_cast<size_t>(y) * rb.RowPitch,
            outRowBytes);
    }
    m_ctx->Unmap(m_stagingTex.Get(), 0);
    return true;
}

CrtMode D3D11Presenter::cycle_crt_mode() {
    const int next = (m_crtMode.load(std::memory_order_relaxed) + 1) % 3;
    m_crtMode.store(next, std::memory_order_relaxed);
    return static_cast<CrtMode>(next);
}

void D3D11Presenter::set_crt_mode(CrtMode mode) {
    m_crtMode.store(static_cast<int>(mode), std::memory_order_relaxed);
}

CrtMode D3D11Presenter::crt_mode() const {
    return static_cast<CrtMode>(m_crtMode.load(std::memory_order_relaxed));
}

void D3D11Presenter::set_motion_interp(bool enabled) {
    m_motionInterp.store(enabled, std::memory_order_relaxed);
}

bool D3D11Presenter::motion_interp() const {
    return m_motionInterp.load(std::memory_order_relaxed);
}

void D3D11Presenter::set_vsync(bool enabled) {
    m_vsync.store(enabled, std::memory_order_relaxed);
}

void D3D11Presenter::set_target_present_hz(int hz) {
    m_targetPresentHz.store(std::clamp(hz, 20, 240), std::memory_order_relaxed);
}

void D3D11Presenter::set_hd2d_enabled(bool enabled) {
    m_hd2dEnabled.store(enabled, std::memory_order_relaxed);
}

void D3D11Presenter::set_fmv_subtitles_enabled(bool enabled) {
    m_fmvSubtitlesEnabled.store(enabled, std::memory_order_relaxed);
}

void D3D11Presenter::set_crt_params(
    float scanlineStrength,
    float maskStrength,
    float bloomStrength,
    float crtSharpness,
    float crtCurvature,
    float crtBrightness) {
    m_scanlineStrength.store(std::clamp(scanlineStrength, 0.0f, 1.0f), std::memory_order_relaxed);
    m_maskStrength.store(std::clamp(maskStrength, 0.0f, 1.0f), std::memory_order_relaxed);
    m_bloomStrength.store(std::clamp(bloomStrength, 0.0f, 0.5f), std::memory_order_relaxed);
    m_crtSharpness.store(std::clamp(crtSharpness, 1.0f, 5.0f), std::memory_order_relaxed);
    m_crtCurvature.store(std::clamp(crtCurvature, 0.00f, 0.08f), std::memory_order_relaxed);
    m_crtBrightness.store(std::clamp(crtBrightness, 0.80f, 1.40f), std::memory_order_relaxed);
}

void D3D11Presenter::update_overlay_menu(OverlayMenu& menu, int outW, int outH) {
    if (!menu.is_open()) {
        clear_overlay_menu();
        return;
    }
    if (!menu.ensure_rendered(outW, outH)) return;
    if (m_submittedMenuVisible && m_submittedMenuGen == menu.generation()) {
        return;
    }
    auto bufCopy = std::make_shared<std::vector<uint8_t>>(menu.bgra8());
    std::lock_guard<std::mutex> lock(m_menuMutex);
    m_menuSnapshot.visible = true;
    m_menuSnapshot.dstX = menu.dst_x();
    m_menuSnapshot.dstY = menu.dst_y();
    m_menuSnapshot.texW = menu.tex_width();
    m_menuSnapshot.texH = menu.tex_height();
    m_menuSnapshot.generation = menu.generation();
    m_menuSnapshot.bgra8 = std::move(bufCopy);
    m_submittedMenuGen = menu.generation();
    m_submittedMenuVisible = true;
}

void D3D11Presenter::clear_overlay_menu() {
    if (!m_submittedMenuVisible) return;
    std::lock_guard<std::mutex> lock(m_menuMutex);
    m_menuSnapshot.visible = false;
    m_menuSnapshot.bgra8.reset();
    m_submittedMenuVisible = false;
}

void D3D11Presenter::active_geometry(ViewportRect& outVp, int& outLogW, int& outLogH) const {
    outLogW = m_latestW.load(std::memory_order_relaxed);
    outLogH = m_latestH.load(std::memory_order_relaxed);
    outVp = compute_viewport(
        outLogW,
        outLogH,
        m_outW.load(std::memory_order_relaxed),
        m_outH.load(std::memory_order_relaxed),
        1.0f);
}

bool D3D11Presenter::draw_current_frame(
    ID3D11RenderTargetView* rtv,
    int outW,
    int outH,
    int srcW,
    int srcH,
    CrtMode mode,
    const std::string& subtitleUtf8,
    bool maskSubtitleBar,
    float temporalAlpha,
    int interpMode,
    float subPixelOffsetX,
    float subPixelOffsetY,
    bool hasFgTex) {
    if (!rtv || !m_srcSrv) return false;

    const bool currHd = m_currIsHd4x && (m_compSrv != nullptr);
    const bool prevHd = m_prevIsHd4x && (m_prevCompSrv != nullptr);
    const bool useFade = (interpMode == 2) && m_hasPrevSrc && (m_prevSrcSrv != nullptr) && (temporalAlpha < 0.999f);
    ID3D11ShaderResourceView* activeSrv = currHd ? m_compSrv.Get() : m_srcSrv.Get();
    ID3D11ShaderResourceView* prevSrv = useFade ? (prevHd ? m_prevCompSrv.Get() : m_prevSrcSrv.Get()) : nullptr;
    const int effSrcW = currHd ? m_compW : srcW;
    const int effSrcH = currHd ? m_compH : srcH;

    const float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    m_ctx->ClearRenderTargetView(rtv, clearColor);

    const ViewportRect vp = compute_viewport(srcW, srcH, outW, outH, 1.0f);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    auto* cb = static_cast<PresentCB*>(mapped.pData);
    cb->srcW = static_cast<float>(effSrcW);
    cb->srcH = static_cast<float>(effSrcH);
    cb->crtMode = static_cast<int32_t>(mode);
    cb->scanlineStrength = m_scanlineStrength.load(std::memory_order_relaxed);
    cb->maskStrength = m_maskStrength.load(std::memory_order_relaxed);
    cb->bloomStrength = m_bloomStrength.load(std::memory_order_relaxed);
    cb->logicalW = static_cast<float>(srcW);
    cb->logicalH = static_cast<float>(srcH);
    cb->isHd4x = currHd ? 1 : 0;
    cb->prevIsHd4x = (useFade && prevHd) ? 1 : 0;
    cb->temporalAlpha = useFade ? std::clamp(temporalAlpha, 0.0f, 1.0f) : 1.0f;
    cb->hasPrevTex = useFade ? 1 : 0;
    cb->subPixelOffsetX = useFade ? 0.0f : subPixelOffsetX;
    cb->subPixelOffsetY = useFade ? 0.0f : subPixelOffsetY;
    cb->interpMode = useFade ? 2 : 0;
    cb->crtSharpness = m_crtSharpness.load(std::memory_order_relaxed);
    cb->crtCurvature = m_crtCurvature.load(std::memory_order_relaxed);
    cb->crtBrightness = m_crtBrightness.load(std::memory_order_relaxed);
    cb->hasFgTex = (hasFgTex && m_fgSrv) ? 1 : 0;
    cb->pad1 = 0.0f;
    m_ctx->Unmap(m_cb.Get(), 0);

    D3D11_VIEWPORT d3dVp{};
    d3dVp.TopLeftX = static_cast<float>(vp.x);
    d3dVp.TopLeftY = static_cast<float>(vp.y);
    d3dVp.Width = static_cast<float>(vp.w);
    d3dVp.Height = static_cast<float>(vp.h);
    d3dVp.MinDepth = 0.0f;
    d3dVp.MaxDepth = 1.0f;

    ID3D11RenderTargetView* rtvs[1] = {rtv};
    ID3D11Buffer* cbs[1] = {m_cb.Get()};
    ID3D11ShaderResourceView* srvs[1] = {activeSrv};
    ID3D11ShaderResourceView* prevSrvs[1] = {prevSrv};
    ID3D11ShaderResourceView* fgSrvs[1] = {(hasFgTex && m_fgSrv) ? m_fgSrv.Get() : nullptr};
    ID3D11SamplerState* samps[2] = {m_sampler.Get(), m_pointSampler.Get()};

    m_ctx->OMSetRenderTargets(1, rtvs, nullptr);
    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    m_ctx->RSSetViewports(1, &d3dVp);
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    m_ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, cbs);
    m_ctx->PSSetShaderResources(0, 1, srvs);
    m_ctx->PSSetShaderResources(3, 1, prevSrvs);
    m_ctx->PSSetShaderResources(4, 1, fgSrvs);
    m_ctx->PSSetSamplers(0, 2, samps);
    m_ctx->Draw(3, 0);

    const bool subAllowed = m_fmvSubtitlesEnabled.load(std::memory_order_relaxed);
    // Optional high-resolution English FMV subtitle pass over lower safe zone of viewport
    if (subAllowed && !subtitleUtf8.empty() && m_subPs && m_alphaBlend && ensure_subtitle_texture(subtitleUtf8, maskSubtitleBar)) {
        const float topFrac = maskSubtitleBar ? 0.72f : 0.78f;
        const float barFrac = maskSubtitleBar ? 0.28f : 0.20f;
        D3D11_VIEWPORT subVp{};
        subVp.TopLeftX = static_cast<float>(vp.x);
        subVp.TopLeftY = static_cast<float>(vp.y) + static_cast<float>(vp.h) * topFrac;
        subVp.Width = static_cast<float>(vp.w);
        subVp.Height = static_cast<float>(vp.h) * barFrac;
        subVp.MinDepth = 0.0f;
        subVp.MaxDepth = 1.0f;

        const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        ID3D11ShaderResourceView* subSrvs[1] = {m_subSrv.Get()};
        m_ctx->OMSetBlendState(m_alphaBlend.Get(), blendFactor, 0xFFFFFFFFu);
        m_ctx->RSSetViewports(1, &subVp);
        m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
        m_ctx->PSSetShader(m_subPs.Get(), nullptr, 0);
        m_ctx->PSSetShaderResources(0, 1, subSrvs);
        m_ctx->PSSetSamplers(0, 1, samps);
        m_ctx->Draw(3, 0);
        m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    }

    // Crisp native-resolution F1/Home overlay settings menu pass (after CRT-Lottes & subtitles)
    OverlayGpuSnapshot menuSnap;
    {
        std::lock_guard<std::mutex> lock(m_menuMutex);
        if (m_menuSnapshot.visible) {
            menuSnap = m_menuSnapshot;
        }
    }
    if (menuSnap.visible && m_subPs && m_alphaBlend && ensure_menu_texture(menuSnap)) {
        D3D11_VIEWPORT menuVp{};
        menuVp.TopLeftX = static_cast<float>(menuSnap.dstX);
        menuVp.TopLeftY = static_cast<float>(menuSnap.dstY);
        menuVp.Width = static_cast<float>(menuSnap.texW);
        menuVp.Height = static_cast<float>(menuSnap.texH);
        menuVp.MinDepth = 0.0f;
        menuVp.MaxDepth = 1.0f;

        const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        ID3D11ShaderResourceView* menuSrvs[1] = {m_menuSrv.Get()};
        m_ctx->OMSetBlendState(m_alphaBlend.Get(), blendFactor, 0xFFFFFFFFu);
        m_ctx->RSSetViewports(1, &menuVp);
        m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
        m_ctx->PSSetShader(m_subPs.Get(), nullptr, 0);
        m_ctx->PSSetShaderResources(0, 1, menuSrvs);
        m_ctx->PSSetSamplers(0, 1, samps);
        m_ctx->Draw(3, 0);
        m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    }

    ID3D11ShaderResourceView* nullSrv[1] = {nullptr};
    m_ctx->PSSetShaderResources(0, 1, nullSrv);
    m_ctx->PSSetShaderResources(3, 1, nullSrv);
    m_ctx->PSSetShaderResources(4, 1, nullSrv);
    return true;
}

void D3D11Presenter::present_thread_main() {
    timeBeginPeriod(1);
    HighResTimer timer;
    int monitorHz = query_monitor_refresh_hz(m_hwnd);
    auto nextFrameDeadline = std::chrono::steady_clock::now();

    std::vector<uint8_t> uploadBuf;
    std::vector<uint8_t> frameFgBuf;
    std::vector<HdQuadDraw> frameHdQuads;
    std::string frameSubtitle;
    bool frameSubMask = false;
    bool frameHasFg = false;
    float frameSubPixelX = 0.0f;
    float frameSubPixelY = 0.0f;
    std::vector<uint8_t> dumpBgra;
    int curOutW = m_outW.load(std::memory_order_relaxed);
    int curOutH = m_outH.load(std::memory_order_relaxed);
    bool dumpDirReady = false;
    bool exitTriggered = false;
    std::vector<uint8_t> currLogicBgra;
    int currLogicW = 0;
    int currLogicH = 0;
    auto lastLogicTickTime = std::chrono::steady_clock::now();
    bool uniformFadeActive = false;
    m_lastCompHdAllowed = m_hd2dEnabled.load(std::memory_order_relaxed);

    while (m_running.load(std::memory_order_acquire)) {
        const auto start = std::chrono::steady_clock::now();
        const int targetHz = std::clamp(m_targetPresentHz.load(std::memory_order_relaxed), 20, 240);
        const auto framePeriod = std::chrono::microseconds(1000000 / targetHz);

        if (!m_headlessOffscreen && m_resizePending.exchange(false, std::memory_order_acq_rel)) {
            const int newW = m_pendingOutW.load(std::memory_order_relaxed);
            const int newH = m_pendingOutH.load(std::memory_order_relaxed);
            if (newW > 0 && newH > 0 && (newW != curOutW || newH != curOutH)) {
                apply_swapchain_resize(newW, newH);
                curOutW = newW;
                curOutH = newH;
            }
            monitorHz = query_monitor_refresh_hz(m_hwnd);
        }

        bool hasFrame = false;
        bool dirty = false;
        bool isNewTick = false;
        int srcW = 640, srcH = 480;
        int dumpIndex = -1;
        auto pull_frame = [&]() {
            std::lock_guard<std::mutex> lock(m_frameMutex);
            hasFrame = m_hasFrame;
            srcW = m_latestW.load(std::memory_order_relaxed);
            srcH = m_latestH.load(std::memory_order_relaxed);
            if (m_frameDirty && hasFrame) {
                uploadBuf = m_latestBgra;
                frameFgBuf = m_latestFgBgra;
                frameHasFg = !frameFgBuf.empty() && frameFgBuf.size() == uploadBuf.size();
                frameHdQuads = m_latestHdQuads;
                frameSubtitle = m_latestSubtitle;
                frameSubMask = m_latestSubMask;
                frameSubPixelX = m_latestSubPixelX;
                frameSubPixelY = m_latestSubPixelY;
                isNewTick = m_pendingLogicTick;
                m_pendingLogicTick = false;
                m_frameDirty = false;
                dirty = true;
            }
            if (dumpIndex < 0 && hasFrame && m_pendingDumpCount > 0) {
                dumpIndex = m_nextDumpIndex++;
                --m_pendingDumpCount;
            }
        };

        pull_frame();
        if (!dirty && !m_headlessOffscreen && m_frameReadyEvent && m_stopEvent && m_running.load(std::memory_order_acquire)) {
            const DWORD waitMs = static_cast<DWORD>(std::clamp<int64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(framePeriod).count() / 2, 2, 12));
            HANDLE waits[2] = {m_stopEvent, m_frameReadyEvent};
            if (WaitForMultipleObjects(2, waits, FALSE, waitMs) == WAIT_OBJECT_0 + 1) {
                pull_frame();
            }
        }

        HRESULT presentHr = S_OK;
        dumpBgra.clear();
        if (hasFrame && m_rtv) {
            const bool hdAllowed = m_hd2dEnabled.load(std::memory_order_relaxed);
            const bool hdToggled = (hdAllowed != m_lastCompHdAllowed);
            if (dirty && ensure_source_texture(srcW, srcH)) {
                if (frameHasFg) {
                    upload_dynamic_bgra8(m_fgTex.Get(), frameFgBuf.data(), srcW, srcH);
                }
                const bool sizeChanged = (!m_hasPrevSrc || currLogicW != srcW || currLogicH != srcH || currLogicBgra.empty());
                if (sizeChanged || hdToggled) {
                    upload_dynamic_bgra8(m_srcTex.Get(), uploadBuf.data(), srcW, srcH);
                    upload_dynamic_bgra8(m_prevSrcTex.Get(), uploadBuf.data(), srcW, srcH);
                    m_currIsHd4x = hdAllowed && !frameHdQuads.empty() &&
                                   compose_hd_quads(srcW, srcH, m_srcSrv.Get(), frameHdQuads);
                    m_prevIsHd4x = m_currIsHd4x;
                    m_lastCompHdAllowed = hdAllowed;
                    currLogicBgra = uploadBuf;
                    currLogicW = srcW;
                    currLogicH = srcH;
                    lastLogicTickTime = start;
                    uniformFadeActive = false;
                    m_hasPrevSrc = true;
                } else if (isNewTick) {
                    const float coarseDiff = compute_coarse_luma_diff(currLogicBgra.data(), uploadBuf.data(), srcW, srcH);
                    const bool isFade = (frameSubPixelX == 0.0f && frameSubPixelY == 0.0f) &&
                                        coarseDiff <= 0.28f &&
                                        detect_uniform_fade(currLogicBgra.data(), uploadBuf.data(), srcW, srcH);
                    const bool isCut = !isFade && (coarseDiff > 0.14f);
                    if (isCut) {
                        upload_dynamic_bgra8(m_srcTex.Get(), uploadBuf.data(), srcW, srcH);
                        upload_dynamic_bgra8(m_prevSrcTex.Get(), uploadBuf.data(), srcW, srcH);
                        m_currIsHd4x = hdAllowed && !frameHdQuads.empty() &&
                                       compose_hd_quads(srcW, srcH, m_srcSrv.Get(), frameHdQuads);
                        m_prevIsHd4x = m_currIsHd4x;
                        uniformFadeActive = false;
                    } else {
                        std::swap(m_srcTex, m_prevSrcTex);
                        std::swap(m_srcSrv, m_prevSrcSrv);
                        upload_dynamic_bgra8(m_srcTex.Get(), uploadBuf.data(), srcW, srcH);
                        std::swap(m_compTex, m_prevCompTex);
                        std::swap(m_compRtv, m_prevCompRtv);
                        std::swap(m_compSrv, m_prevCompSrv);
                        m_prevIsHd4x = m_currIsHd4x;
                        m_currIsHd4x = hdAllowed && !frameHdQuads.empty() &&
                                       compose_hd_quads(srcW, srcH, m_srcSrv.Get(), frameHdQuads);
                        uniformFadeActive = isFade;
                    }
                    currLogicBgra = uploadBuf;
                    lastLogicTickTime = start;
                } else if (!(uniformFadeActive && frameSubPixelX == 0.0f && frameSubPixelY == 0.0f && uploadBuf == currLogicBgra)) {
                    upload_dynamic_bgra8(m_srcTex.Get(), uploadBuf.data(), srcW, srcH);
                    if (hdAllowed && !frameHdQuads.empty()) {
                        m_currIsHd4x = compose_hd_quads(srcW, srcH, m_srcSrv.Get(), frameHdQuads);
                    } else {
                        m_currIsHd4x = false;
                    }
                    uniformFadeActive = false;
                }
            } else if (hdToggled && m_srcSrv && !currLogicBgra.empty() &&
                       currLogicW > 0 && currLogicH > 0 && currLogicW == m_srcTexW && currLogicH == m_srcTexH) {
                m_currIsHd4x = hdAllowed && !frameHdQuads.empty() &&
                               compose_hd_quads(currLogicW, currLogicH, m_srcSrv.Get(), frameHdQuads);
                m_prevIsHd4x = m_currIsHd4x;
                m_lastCompHdAllowed = hdAllowed;
                uniformFadeActive = false;
            }
            if (m_srcSrv) {
                float effAlpha = 1.0f;
                int effMode = 0;
                const bool hasQaAlpha = (m_cfg.qaInterpAlpha >= 0.0f);
                if (motion_interp() && (!m_headlessOffscreen || hasQaAlpha) && uniformFadeActive && m_hasPrevSrc && m_prevSrcSrv &&
                    frameSubPixelX == 0.0f && frameSubPixelY == 0.0f) {
                    if (hasQaAlpha) {
                        effAlpha = std::clamp(m_cfg.qaInterpAlpha, 0.0f, 1.0f);
                    } else {
                        constexpr float kEstLogicPeriodSec = 0.040f;
                        const float elapsedSec = std::chrono::duration<float>(start - lastLogicTickTime).count();
                        effAlpha = std::clamp(elapsedSec / kEstLogicPeriodSec, 0.0f, 1.0f);
                    }
                    if (effAlpha < 0.999f) effMode = 2;
                }
                draw_current_frame(
                    m_rtv.Get(), curOutW, curOutH, srcW, srcH, crt_mode(),
                    frameSubtitle, frameSubMask,
                    effAlpha, effMode, frameSubPixelX, frameSubPixelY, frameHasFg);
                if (dumpIndex >= 0) {
                    if (m_headlessOffscreen && m_offscreenTex) {
                        capture_target_bgra8(m_offscreenTex.Get(), curOutW, curOutH, dumpBgra);
                    } else if (m_swapChain) {
                        Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuf;
                        if (SUCCEEDED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf)))) {
                            capture_target_bgra8(backBuf.Get(), curOutW, curOutH, dumpBgra);
                        }
                    }
                }
                if (!m_headlessOffscreen && m_swapChain && m_running.load(std::memory_order_acquire)) {
                    const bool vsyncNow = m_vsync.load(std::memory_order_relaxed);
                    presentHr = m_swapChain->Present(vsyncNow ? 1 : 0, 0);
                }
            }
        }

        if (dumpIndex >= 0 && !dumpBgra.empty() && !m_cfg.qaDumpDir.empty()) {
            if (!dumpDirReady) {
                std::error_code ec;
                std::filesystem::create_directories(std::filesystem::path(utf8_to_wstring(m_cfg.qaDumpDir)), ec);
                dumpDirReady = true;
            }
            char pngName[64], finalRqaName[64], nativeRqaName[64];
            std::snprintf(pngName, sizeof(pngName), "frame_%05d.png", dumpIndex);
            std::snprintf(finalRqaName, sizeof(finalRqaName), "frame_%05d_final.rqabuf", dumpIndex);
            std::snprintf(nativeRqaName, sizeof(nativeRqaName), "frame_%05d_native_1x.rqabuf", dumpIndex);

            const bool pngOk = write_bgra8_png(join_path(m_cfg.qaDumpDir, pngName), curOutW, curOutH, dumpBgra.data());
            const ViewportRect activeVp = compute_viewport(srcW, srcH, curOutW, curOutH, 1.0f);
            const float scaleF = (srcH > 0) ? (static_cast<float>(activeVp.h) / static_cast<float>(srcH)) : 1.0f;
            const uint8_t* finalPtr = dumpBgra.data();
            size_t finalSize = dumpBgra.size();
            int finalW = curOutW;
            int finalH = curOutH;
            std::vector<uint8_t> finalCropBgra;
            if (activeVp.w > 0 && activeVp.h > 0 &&
                activeVp.x >= 0 && activeVp.y >= 0 &&
                activeVp.x + activeVp.w <= curOutW && activeVp.y + activeVp.h <= curOutH &&
                (activeVp.w < curOutW || activeVp.h < curOutH)) {
                finalW = activeVp.w;
                finalH = activeVp.h;
                const size_t fullRow = static_cast<size_t>(curOutW) * 4u;
                const size_t cropRow = static_cast<size_t>(finalW) * 4u;
                finalCropBgra.resize(cropRow * static_cast<size_t>(finalH));
                for (int y = 0; y < finalH; ++y) {
                    std::memcpy(
                        finalCropBgra.data() + static_cast<size_t>(y) * cropRow,
                        dumpBgra.data() + static_cast<size_t>(activeVp.y + y) * fullRow + static_cast<size_t>(activeVp.x) * 4u,
                        cropRow);
                }
                finalPtr = finalCropBgra.data();
                finalSize = finalCropBgra.size();
            }
            const bool finalOk = write_rqabuf(
                join_path(m_cfg.qaDumpDir, finalRqaName),
                static_cast<uint32_t>(finalW),
                static_cast<uint32_t>(finalH),
                static_cast<uint32_t>(finalW) * 4u,
                RqaPixelFormat::Bgra8Unorm,
                RqaSemantic::Final,
                static_cast<uint32_t>(dumpIndex),
                scaleF,
                kRqaFlagTopLeftOrigin | kRqaFlagSrgb,
                finalPtr,
                finalSize);
            std::vector<uint8_t> nativeWithFg;
            const uint8_t* nativePtr = uploadBuf.data();
            size_t nativeSize = uploadBuf.size();
            if (frameHasFg && !uploadBuf.empty()) {
                nativeWithFg = uploadBuf;
                for (size_t i = 0; i < nativeWithFg.size(); i += 4u) {
                    if (frameFgBuf[i + 3u] > 127u) {
                        nativeWithFg[i + 0u] = frameFgBuf[i + 0u];
                        nativeWithFg[i + 1u] = frameFgBuf[i + 1u];
                        nativeWithFg[i + 2u] = frameFgBuf[i + 2u];
                        nativeWithFg[i + 3u] = 255u;
                    }
                }
                nativePtr = nativeWithFg.data();
                nativeSize = nativeWithFg.size();
            }
            const bool nativeOk = !uploadBuf.empty() && write_rqabuf(
                join_path(m_cfg.qaDumpDir, nativeRqaName),
                static_cast<uint32_t>(srcW),
                static_cast<uint32_t>(srcH),
                static_cast<uint32_t>(srcW) * 4u,
                RqaPixelFormat::Bgra8Unorm,
                RqaSemantic::Native1x,
                static_cast<uint32_t>(dumpIndex),
                1.0f,
                kRqaFlagTopLeftOrigin | kRqaFlagSrgb,
                nativePtr,
                nativeSize);

            if (finalOk) {
                wchar_t exePathW[MAX_PATH] = {};
                const DWORD exeLen = GetModuleFileNameW(nullptr, exePathW, static_cast<DWORD>(std::size(exePathW)));
                const std::string exePathUtf8 = (exeLen > 0 && exeLen < std::size(exePathW))
                                                    ? wide_to_utf8(std::wstring(exePathW, exeLen))
                                                    : std::string{};
                m_manifestFrames.push_back(QaDumpFrameEntry{
                    dumpIndex,
                    finalRqaName,
                    nativeOk ? std::string(nativeRqaName) : std::string{},
                });
                write_qa_manifest_json(join_path(m_cfg.qaDumpDir, "manifest.json"), "hsj_qa", exePathUtf8, m_manifestFrames);
            }

            const int written = m_writtenDumps.fetch_add(1, std::memory_order_acq_rel) + 1;
            RuntimeLogger::instance().logf(
                "QA dump #%d (%dx%d <- %dx%d): png=%d final_rqabuf=%d native_rqabuf=%d",
                dumpIndex, curOutW, curOutH, srcW, srcH, pngOk ? 1 : 0, finalOk ? 1 : 0, nativeOk ? 1 : 0);

            if (!exitTriggered && m_cfg.qaExitAfterDumps > 0 && written >= m_cfg.qaExitAfterDumps) {
                exitTriggered = true;
                RuntimeLogger::instance().logf("Reached qa_exit_after_dumps=%d, requesting clean exit", m_cfg.qaExitAfterDumps);
                if (m_onExitAfterDumps) {
                    m_onExitAfterDumps();
                }
                break;
            }
        }

        const auto nowAfter = std::chrono::steady_clock::now();
        const bool directVsync = !m_headlessOffscreen && m_vsync.load(std::memory_order_relaxed) &&
                                 (m_swapChain != nullptr) && (targetHz >= monitorHz - 1) &&
                                 (presentHr == S_OK) && ((nowAfter - start) >= framePeriod / 2);
        if (directVsync) {
            nextFrameDeadline = nowAfter + framePeriod;
        } else if (m_running.load(std::memory_order_acquire)) {
            nextFrameDeadline += framePeriod;
            if (nowAfter > nextFrameDeadline + framePeriod * 2 || nextFrameDeadline < nowAfter - framePeriod) {
                nextFrameDeadline = nowAfter + framePeriod;
            }
            timer.wait_until(nextFrameDeadline, m_stopEvent);
        }
        if (m_presentReadyEvent && m_running.load(std::memory_order_acquire)) {
            SetEvent(m_presentReadyEvent);
        }
    }

    timeEndPeriod(1);
}

bool D3D11Presenter::render_offscreen_bgra8(
    const uint8_t* srcBgra8,
    int srcW,
    int srcH,
    CrtMode mode,
    std::vector<uint8_t>& outBgra8,
    const std::string* subtitleUtf8,
    bool maskSubtitleBar,
    const std::vector<HdQuadDraw>* hdQuads,
    float temporalAlpha,
    float subPixelOffsetX,
    float subPixelOffsetY,
    const uint8_t* fgBgra8) {
    if (!srcBgra8 || srcW <= 0 || srcH <= 0) return false;
    std::lock_guard<std::mutex> lock(m_gpuMutex);
    if (!m_device || !m_rtv || !m_offscreenTex || !m_stagingTex) {
        m_lastError = "Offscreen presenter not initialized";
        return false;
    }
    const bool sizeMatch = (m_srcTex != nullptr && m_srcTexW == srcW && m_srcTexH == srcH);
    if (!ensure_source_texture(srcW, srcH)) return false;

    const size_t expectedBytes = static_cast<size_t>(srcW) * static_cast<size_t>(srcH) * 4u;
    bool hasValidPrev = sizeMatch && m_hasPrevSrc && m_offscreenPrevBgra.size() == expectedBytes;
    bool isFade = false;
    bool sceneCut = !hasValidPrev;
    if (hasValidPrev) {
        const float meanDiff = compute_coarse_luma_diff(m_offscreenPrevBgra.data(), srcBgra8, srcW, srcH);
        isFade = motion_interp() && (subPixelOffsetX == 0.0f && subPixelOffsetY == 0.0f) &&
                 meanDiff <= 0.28f && detect_uniform_fade(m_offscreenPrevBgra.data(), srcBgra8, srcW, srcH);
        if (!isFade && meanDiff > 0.14f) {
            sceneCut = true;
        }
    }

    const bool hdAllowed = m_hd2dEnabled.load(std::memory_order_relaxed);
    static const std::vector<HdQuadDraw> kEmptyQuads;
    const std::vector<HdQuadDraw>& quadsRef = hdQuads ? *hdQuads : kEmptyQuads;
    const bool cutOrToggle = sceneCut || (hdAllowed != m_lastCompHdAllowed);
    if (cutOrToggle) {
        if (!upload_dynamic_bgra8(m_srcTex.Get(), srcBgra8, srcW, srcH)) {
            m_lastError = "Map(m_srcTex) failed";
            return false;
        }
        upload_dynamic_bgra8(m_prevSrcTex.Get(), srcBgra8, srcW, srcH);
        m_currIsHd4x = hdAllowed && !quadsRef.empty() &&
                       compose_hd_quads(srcW, srcH, m_srcSrv.Get(), quadsRef);
        m_prevIsHd4x = m_currIsHd4x;
    } else {
        std::swap(m_srcTex, m_prevSrcTex);
        std::swap(m_srcSrv, m_prevSrcSrv);
        if (!upload_dynamic_bgra8(m_srcTex.Get(), srcBgra8, srcW, srcH)) {
            std::swap(m_srcTex, m_prevSrcTex);
            std::swap(m_srcSrv, m_prevSrcSrv);
            m_lastError = "Map(m_srcTex) failed";
            return false;
        }
        std::swap(m_compTex, m_prevCompTex);
        std::swap(m_compRtv, m_prevCompRtv);
        std::swap(m_compSrv, m_prevCompSrv);
        m_prevIsHd4x = m_currIsHd4x;
        m_currIsHd4x = hdAllowed && !quadsRef.empty() &&
                       compose_hd_quads(srcW, srcH, m_srcSrv.Get(), quadsRef);
    }
    const bool hasFgTex = (fgBgra8 != nullptr) && upload_dynamic_bgra8(m_fgTex.Get(), fgBgra8, srcW, srcH);
    m_lastCompHdAllowed = hdAllowed;
    m_offscreenPrevBgra.assign(srcBgra8, srcBgra8 + expectedBytes);
    m_hasPrevSrc = true;

    const float effAlpha = (!motion_interp() || cutOrToggle) ? 1.0f : std::clamp(temporalAlpha, 0.0f, 1.0f);
    const int interpMode = (motion_interp() && !cutOrToggle && isFade && effAlpha < 0.999f) ? 2 : 0;
    const float effSubX = motion_interp() ? subPixelOffsetX : 0.0f;
    const float effSubY = motion_interp() ? subPixelOffsetY : 0.0f;

    const int outW = m_outW.load(std::memory_order_relaxed);
    const int outH = m_outH.load(std::memory_order_relaxed);
    const std::string sub = subtitleUtf8 ? *subtitleUtf8 : std::string{};
    if (!draw_current_frame(
            m_rtv.Get(), outW, outH, srcW, srcH, mode,
            sub, maskSubtitleBar,
            effAlpha, interpMode, effSubX, effSubY, hasFgTex)) {
        m_lastError = "draw_current_frame failed";
        return false;
    }
    return capture_target_bgra8(m_offscreenTex.Get(), outW, outH, outBgra8);
}

} // namespace hsj

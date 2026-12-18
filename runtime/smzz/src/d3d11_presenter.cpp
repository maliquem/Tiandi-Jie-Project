#include "d3d11_presenter.h"

#include "png_writer.h"
#include "runtime_util.h"

#include <d3dcompiler.h>
#include <mmsystem.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>

namespace smzz {
namespace {

struct alignas(16) PresentCB {
    float srcW;
    float srcH;
    int32_t crtMode;
    float scanlineStrength;
    float maskStrength;
    float bloomStrength;
    float logicalH;
    int32_t isHd4x;
};
static_assert(sizeof(PresentCB) == 32, "PresentCB must be 16-byte aligned");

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
};
static_assert(sizeof(HdOverlayCB) == 48, "HdOverlayCB must be 16-byte aligned");

// Embedded HLSL:
//   - VSMain / PSMain: sharp anti-shimmer 1x pixel art + optional 4x HD sampling + 200-line CRT presets.
//   - VSHdQuadMain / PSHdOverlayMain: 4x Bucket-B illustration composition with exact 1x RGB555 occlusion.
//   - PSSubtitleMain: high-resolution FMV subtitle overlay alpha pass.
static constexpr const char kShaderSource[] = R"HLSL(
cbuffer PresentCB : register(b0) {
    float2 uSrcSize;
    int    uCrtMode;
    float  uScanlineStrength;
    float  uMaskStrength;
    float  uBloomStrength;
    float  uLogicalH;
    int    uIsHd4x;
};

cbuffer HdOverlayCB : register(b1) {
    float2 uHdSrcSize;
    float2 uQuadDstPos;
    float2 uQuadSize;
    float2 uQuadSrcPos;
    float2 uPicSize;
    float  uFadeScale;
    float  uTolerance;
};

Texture2D    uFrameTex : register(t0);
Texture2D    uHdTex    : register(t1);
Texture2D    uRefTex   : register(t2);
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
    // 2 triangles covering [uQuadDstPos .. uQuadDstPos + uQuadSize] in logical screen space
    float2 corner = float2(0.0, 0.0);
    if (vid == 1 || vid == 3 || vid == 4) corner.x = 1.0;
    if (vid == 2 || vid == 4 || vid == 5) corner.y = 1.0;

    float2 scrPx = uQuadDstPos + corner * uQuadSize;
    float2 scrUv = scrPx / uHdSrcSize;
    float2 ndc = float2(scrUv.x * 2.0 - 1.0, 1.0 - scrUv.y * 2.0);

    HdVSOut o;
    o.pos = float4(ndc, 0.0, 1.0);
    o.screenUv = scrUv;
    o.picUv = (uQuadSrcPos + corner * uQuadSize) / uPicSize;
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

float4 PSSubtitleMain(VSOut inp) : SV_Target {
    return uFrameTex.Sample(uLinear, inp.uv);
}

float2 SharpPixelUV(float2 uv, float2 srcSize) {
    float2 texel = uv * srcSize;
    float2 fw = max(fwidth(texel), float2(1e-4, 1e-4));
    float2 t = texel - 0.5;
    float2 snapped = floor(t) + 0.5 + clamp((frac(t) - 0.5) / fw + 0.5, 0.0, 1.0);
    return snapped / srcSize;
}

float3 ToLinear(float3 c) {
    return pow(max(c, 0.0), 2.2);
}

float3 ToSrgb(float3 c) {
    return pow(max(c, 0.0), 1.0 / 2.2);
}

float4 PSMain(VSOut inp) : SV_Target {
    float2 uv = (uIsHd4x != 0) ? inp.uv : SharpPixelUV(inp.uv, uSrcSize);
    float3 srgb = uFrameTex.Sample(uLinear, uv).rgb;

    if (uCrtMode == 0) {
        return float4(srgb, 1.0);
    }

    float3 lin = ToLinear(srgb);

    // Subtle horizontal phosphor glow in linear light.
    float2 dx = float2(1.0 / uSrcSize.x, 0.0);
    float3 leftLin  = ToLinear(uFrameTex.Sample(uLinear, uv - dx).rgb);
    float3 rightLin = ToLinear(uFrameTex.Sample(uLinear, uv + dx).rgb);
    float3 glow = (leftLin + rightLin) * 0.5;
    lin = lerp(lin, max(lin, glow), uBloomStrength);

    // Authentic 200-line CRT scanline beam profile even when sampling 4x HD composite.
    float scanPhase = frac(inp.uv.y * uLogicalH) - 0.5;
    float luma = dot(lin, float3(0.2126, 0.7152, 0.0722));
    float beamWidth = lerp(0.32, 0.46, saturate(luma));
    float dist = abs(scanPhase) / beamWidth;
    float beam = exp(-dist * dist * 1.8);
    float scanFactor = lerp(1.0 - uScanlineStrength, 1.0 + uScanlineStrength * 0.25, beam);
    lin *= scanFactor;

    // Phosphor shadow mask in output pixel space.
    float2 px = floor(inp.pos.xy);
    float3 mask = float3(1.0, 1.0, 1.0);
    float mLow = 1.0 - uMaskStrength;
    float mHi  = 1.0 + uMaskStrength * 0.35;

    if (uCrtMode == 1) {
        int col = int(px.x) % 3;
        mask = (col == 0) ? float3(mHi, mLow, mLow)
             : (col == 1) ? float3(mLow, mHi, mLow)
                          : float3(mLow, mLow, mHi);
    } else {
        int rowBlock = int(px.y) / 2;
        int col = (int(px.x) + (rowBlock & 1) * 1) % 3;
        float slotGap = ((int(px.y) % 2) == 1 && ((int(px.x) / 3 + rowBlock) & 1) == 0) ? (1.0 - uMaskStrength * 0.4) : 1.0;
        mask = ((col == 0) ? float3(mHi, mLow, mLow)
              : (col == 1) ? float3(mLow, mHi, mLow)
                           : float3(mLow, mLow, mHi)) * slotGap;
    }

    lin *= mask;
    return float4(saturate(ToSrgb(lin)), 1.0);
}
)HLSL";

std::filesystem::path utf8_to_fs_path(const std::string& utf8) {
    return std::filesystem::path(utf8_to_wstring(utf8));
}

std::string build_dump_file_path(const std::string& dirUtf8, int frameIndex) {
    char name[64];
    std::snprintf(name, sizeof(name), "frame_%05d.png", frameIndex);
    std::string out = dirUtf8;
    if (!out.empty() && out.back() != '\\' && out.back() != '/') {
        out.push_back('\\');
    }
    out.append(name);
    return out;
}

// Rasterizes crisp high-resolution antialiased English FMV subtitles using Win32 GDI into RGBA8 (1440x240).
bool rasterize_subtitle_rgba8(
    const std::string& textUtf8,
    bool maskBottomBar,
    int width,
    int height,
    std::vector<uint8_t>& outRgba8) {
    outRgba8.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0u);
    if (textUtf8.empty() || width <= 0 || height <= 0) return false;

    std::wstring textW = utf8_to_wstring(textUtf8);
    HDC memDc = CreateCompatibleDC(nullptr);
    if (!memDc) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(memDc);
        return false;
    }

    HGDIOBJ oldBmp = SelectObject(memDc, bmp);
    std::memset(bits, 0, static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);

    const bool multiLine = (textW.find(L'\n') != std::wstring::npos) || (textW.size() > 52u);
    const int fontPx = multiLine ? 36 : 44;
    HFONT font = CreateFontW(
        -fontPx, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_ROMAN, L"Georgia");
    if (!font) {
        font = CreateFontW(
            -fontPx, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }
    HGDIOBJ oldFont = font ? SelectObject(memDc, font) : nullptr;

    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(255, 255, 255));

    RECT calcRc{40, 0, width - 40, height};
    const int textH = DrawTextW(
        memDc, textW.c_str(), static_cast<int>(textW.size()),
        &calcRc, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
    const int topY = std::max(16, (height - textH) / 2);
    RECT drawRc{40, topY, width - 40, std::min(height - 8, topY + textH + 8)};
    DrawTextW(
        memDc, textW.c_str(), static_cast<int>(textW.size()),
        &drawRc, DT_CENTER | DT_WORDBREAK);
    GdiFlush();

    // Extract glyph coverage mask + bounding box for sleek cinema pill
    const auto* src = static_cast<const uint8_t*>(bits);
    std::vector<uint8_t> cov(static_cast<size_t>(width) * static_cast<size_t>(height), 0u);
    int minX = width, minY = height, maxX = -1, maxY = -1;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x);
            const uint8_t c = src[idx * 4u + 1u]; // G channel of white-on-black antialiased text
            cov[idx] = c;
            if (c > 8u) {
                minX = std::min(minX, x);
                minY = std::min(minY, y);
                maxX = std::max(maxX, x);
                maxY = std::max(maxY, y);
            }
        }
    }

    if (oldFont) SelectObject(memDc, oldFont);
    if (font) DeleteObject(font);
    SelectObject(memDc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memDc);

    // Draw background bar (solid opaque dark band if masking burned-in ZH subtitles, else sleek translucent pill)
    const int bgX0 = maskBottomBar ? 0 : std::max(16, minX - 36);
    const int bgX1 = maskBottomBar ? width : std::min(width - 16, maxX + 36);
    const int bgY0 = maskBottomBar ? 0 : std::max(4, minY - 18);
    const int bgY1 = maskBottomBar ? height : std::min(height - 4, maxY + 18);
    const uint8_t bgAlpha = maskBottomBar ? 255u : 196u;

    for (int y = bgY0; y < bgY1; ++y) {
        for (int x = bgX0; x < bgX1; ++x) {
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
            outRgba8[o + 0u] = 8u;
            outRgba8[o + 1u] = 9u;
            outRgba8[o + 2u] = 14u;
            outRgba8[o + 3u] = bgAlpha;
        }
    }

    // Composite 2px dark outline/shadow + crisp warm-ivory text
    if (maxX >= minX && maxY >= minY) {
        const int ry0 = std::max(0, minY - 3);
        const int ry1 = std::min(height, maxY + 4);
        const int rx0 = std::max(0, minX - 3);
        const int rx1 = std::min(width, maxX + 4);
        for (int y = ry0; y < ry1; ++y) {
            for (int x = rx0; x < rx1; ++x) {
                uint8_t outline = 0u;
                for (int dy = -2; dy <= 2; ++dy) {
                    const int ny = y + dy;
                    if (ny < 0 || ny >= height) continue;
                    for (int dx = -2; dx <= 2; ++dx) {
                        const int nx = x + dx;
                        if (nx < 0 || nx >= width) continue;
                        outline = std::max(outline, cov[static_cast<size_t>(ny) * static_cast<size_t>(width) + static_cast<size_t>(nx)]);
                    }
                }
                const uint8_t fg = cov[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
                if (outline == 0u && fg == 0u) continue;

                const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
                // Blend dark outline over bar, then warm-white glyph over outline
                const float fa = static_cast<float>(fg) / 255.0f;
                const float oa = static_cast<float>(outline) / 255.0f;
                const float ba = static_cast<float>(outRgba8[o + 3u]) / 255.0f;
                const float outA = std::min(1.0f, std::max({ba, oa * 0.95f, fa}));
                const float baseR = outRgba8[o + 0u] * (1.0f - oa * 0.9f) + 4.0f * (oa * 0.9f);
                const float baseG = outRgba8[o + 1u] * (1.0f - oa * 0.9f) + 4.0f * (oa * 0.9f);
                const float baseB = outRgba8[o + 2u] * (1.0f - oa * 0.9f) + 6.0f * (oa * 0.9f);
                outRgba8[o + 0u] = static_cast<uint8_t>(std::clamp(baseR * (1.0f - fa) + 252.0f * fa, 0.0f, 255.0f));
                outRgba8[o + 1u] = static_cast<uint8_t>(std::clamp(baseG * (1.0f - fa) + 247.0f * fa, 0.0f, 255.0f));
                outRgba8[o + 2u] = static_cast<uint8_t>(std::clamp(baseB * (1.0f - fa) + 234.0f * fa, 0.0f, 255.0f));
                outRgba8[o + 3u] = static_cast<uint8_t>(std::clamp(outA * 255.0f, 0.0f, 255.0f));
            }
        }
    }
    return true;
}

} // namespace

D3D11Presenter::~D3D11Presenter() {
    shutdown();
}

bool D3D11Presenter::create_device_and_shaders() {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;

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
        HRESULT chr = D3DCompile(
            kShaderSource, std::strlen(kShaderSource), "smzz_crt.hlsl",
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

    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(PresentCB);
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(m_device->CreateBuffer(&cbDesc, nullptr, &m_cb))) {
        m_lastError = "CreateBuffer(PresentCB) failed";
        return false;
    }

    cbDesc.ByteWidth = sizeof(HdOverlayCB);
    if (FAILED(m_device->CreateBuffer(&cbDesc, nullptr, &m_hdCb))) {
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
        m_lastError = "CreateSamplerState(linear) failed";
        return false;
    }

    sampDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(m_device->CreateSamplerState(&sampDesc, &m_pointSampler))) {
        m_lastError = "CreateSamplerState(point) failed";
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

    return true;
}

bool D3D11Presenter::ensure_source_texture(int srcW, int srcH) {
    if (m_srcTex && m_srcTexW == srcW && m_srcTexH == srcH) return true;
    m_srcSrv.Reset();
    m_srcTex.Reset();

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(srcW);
    td.Height = static_cast<UINT>(srcH);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DYNAMIC;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_srcTex)) ||
        FAILED(m_device->CreateShaderResourceView(m_srcTex.Get(), nullptr, &m_srcSrv))) {
        m_lastError = "Failed to create dynamic RGBA8 source texture";
        return false;
    }
    m_srcTexW = srcW;
    m_srcTexH = srcH;
    return true;
}

bool D3D11Presenter::ensure_composite_target(int compW, int compH) {
    if (m_compTex && m_compW == compW && m_compH == compH) return true;
    m_compSrv.Reset();
    m_compRtv.Reset();
    m_compTex.Reset();
    m_compW = 0;
    m_compH = 0;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(compW);
    td.Height = static_cast<UINT>(compH);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_compTex)) ||
        FAILED(m_device->CreateRenderTargetView(m_compTex.Get(), nullptr, &m_compRtv)) ||
        FAILED(m_device->CreateShaderResourceView(m_compTex.Get(), nullptr, &m_compSrv))) {
        m_lastError = "Failed to create 4x HD composite render target";
        return false;
    }
    m_compW = compW;
    m_compH = compH;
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
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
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
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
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

D3D11Presenter::CachedGpuHdPic* D3D11Presenter::get_or_upload_hd_pic(const HdPictureData& pic) {
    if (pic.width1x <= 0 || pic.height1x <= 0 || pic.width4x <= 0 || pic.height4x <= 0) return nullptr;
    if (pic.rgba4x.size() < static_cast<size_t>(pic.width4x) * static_cast<size_t>(pic.height4x) * 4u) return nullptr;
    if (pic.refRgba1x.size() < static_cast<size_t>(pic.width1x) * static_cast<size_t>(pic.height1x) * 4u) return nullptr;

    auto it = m_gpuHdCache.find(pic.cacheKey);
    if (it != m_gpuHdCache.end()) {
        return &it->second;
    }
    if (m_gpuHdCache.size() >= 128u) {
        m_gpuHdCache.clear();
    }

    CachedGpuHdPic entry{};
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

    auto [inserted, _] = m_gpuHdCache.emplace(pic.cacheKey, std::move(entry));
    return &inserted->second;
}

bool D3D11Presenter::ensure_subtitle_texture(const std::string& subtitleUtf8, bool maskBottomBar) {
    if (subtitleUtf8.empty()) return false;
    if (m_subSrv && m_cachedSubText == subtitleUtf8 && m_cachedSubMask == maskBottomBar) {
        return true;
    }

    constexpr int kSubW = 1440;
    constexpr int kSubH = 240;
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

bool D3D11Presenter::compose_hd_quads(int srcW, int srcH, const std::vector<HdQuadDraw>& quads) {
    if (quads.empty() || !m_srcSrv) return false;
    const int compW = srcW * 4;
    const int compH = srcH * 4;
    if (!ensure_composite_target(compW, compH)) return false;

    // Pass 1: Blit crisp 1x CDib16 into 4x composite target (every 1x pixel becomes an exact 4x4 block).
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    auto* cb = static_cast<PresentCB*>(mapped.pData);
    cb->srcW = static_cast<float>(srcW);
    cb->srcH = static_cast<float>(srcH);
    cb->crtMode = 0;
    cb->scanlineStrength = 0.0f;
    cb->maskStrength = 0.0f;
    cb->bloomStrength = 0.0f;
    cb->logicalH = static_cast<float>(srcH);
    cb->isHd4x = 0;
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
    ID3D11ShaderResourceView* srvs1[1] = {m_srcSrv.Get()};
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
    m_ctx->PSSetSamplers(0, 1, samps);
    m_ctx->Draw(3, 0);

    // Pass 2: Draw Bucket-B HD quads in painter's order (last-drawn wins on overlap = exact reverse-order eval)
    // discarding any 1x logical texel overwritten by CFont VWF, menu boxes, cursors, MSG_BOX, or Bucket-C sprites.
    const float blendFactor[4] = {0, 0, 0, 0};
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
        m_ctx->Unmap(m_hdCb.Get(), 0);

        ID3D11ShaderResourceView* hdSrvs[3] = {m_srcSrv.Get(), gpuPic->hdSrv.Get(), gpuPic->refSrv.Get()};
        m_ctx->PSSetShaderResources(0, 3, hdSrvs);
        m_ctx->Draw(6, 0);
        drewAny = true;
    }

    ID3D11ShaderResourceView* nullSrvs[3] = {nullptr, nullptr, nullptr};
    m_ctx->PSSetShaderResources(0, 3, nullSrvs);
    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    return drewAny;
}

void D3D11Presenter::reset_gpu_objects() {
    m_gpuHdCache.clear();
    m_subSrv.Reset();
    m_subTex.Reset();
    m_cachedSubText.clear();
    m_cachedSubMask = false;
    m_compSrv.Reset();
    m_compRtv.Reset();
    m_compTex.Reset();
    m_compW = 0;
    m_compH = 0;
    m_srcSrv.Reset();
    m_srcTex.Reset();
    m_srcTexW = 0;
    m_srcTexH = 0;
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
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

bool D3D11Presenter::init_window(HWND hwnd, const RuntimeConfig& cfg) {
    shutdown();
    std::lock_guard<std::mutex> lock(m_gpuMutex);
    m_cfg = cfg;
    m_hwnd = hwnd;
    m_hwndThreadId = GetWindowThreadProcessId(hwnd, nullptr);
    m_crtMode.store(static_cast<int>(cfg.crtMode), std::memory_order_relaxed);
    m_resizePending.store(false, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> flock(m_frameMutex);
        m_frameDirty = false;
        m_hasFrame = false;
        m_submittedCount = 0;
        m_dumpedCount = 0;
        m_pendingDumpIndex = -1;
        m_latestHdQuads.clear();
        m_latestSubtitle.clear();
        m_latestSubMask = false;
    }

    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int initW = std::max<int>(1, rc.right - rc.left);
    const int initH = std::max<int>(1, rc.bottom - rc.top);
    m_outW.store(initW, std::memory_order_relaxed);
    m_outH.store(initH, std::memory_order_relaxed);
    m_pendingOutW.store(initW, std::memory_order_relaxed);
    m_pendingOutH.store(initH, std::memory_order_relaxed);

    if (!create_device_and_shaders()) {
        reset_gpu_objects();
        return false;
    }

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
    scDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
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

    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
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
    m_crtMode.store(static_cast<int>(cfg.crtMode), std::memory_order_relaxed);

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

void D3D11Presenter::submit_frame(
    const uint8_t* rgba8,
    int width,
    int height,
    const std::vector<HdQuadDraw>* hdQuads,
    const std::string* subtitleUtf8,
    bool maskSubtitleBar) {
    if (!rgba8 || width <= 0 || height <= 0) return;

    std::lock_guard<std::mutex> lock(m_frameMutex);
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    m_latestRgba.resize(bytes);
    std::memcpy(m_latestRgba.data(), rgba8, bytes);
    if (hdQuads) {
        m_latestHdQuads = *hdQuads;
    } else {
        m_latestHdQuads.clear();
    }
    if (subtitleUtf8) {
        m_latestSubtitle = *subtitleUtf8;
        m_latestSubMask = maskSubtitleBar;
    } else {
        m_latestSubtitle.clear();
        m_latestSubMask = false;
    }
    m_latestW.store(width, std::memory_order_relaxed);
    m_latestH.store(height, std::memory_order_relaxed);
    m_frameDirty = true;
    m_hasFrame = true;
    ++m_submittedCount;

    if (!m_cfg.qaDumpDir.empty() &&
        m_dumpedCount < m_cfg.qaDumpMaxFrames &&
        (m_submittedCount % static_cast<uint64_t>(std::max(1, m_cfg.qaDumpEveryN))) == 0) {
        m_pendingDumpIndex = m_dumpedCount;
        ++m_dumpedCount;
    }
}

void D3D11Presenter::resize(int outW, int outH) {
    if (outW <= 0 || outH <= 0) return;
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

bool D3D11Presenter::capture_backbuffer_rgba8(int outW, int outH, std::vector<uint8_t>& outRgba8) {
    if (!m_swapChain || outW <= 0 || outH <= 0) return false;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> backBuf;
    if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuf)))) return false;
    if (!ensure_staging_texture(outW, outH)) return false;

    m_ctx->CopyResource(m_stagingTex.Get(), backBuf.Get());

    D3D11_MAPPED_SUBRESOURCE rb{};
    if (FAILED(m_ctx->Map(m_stagingTex.Get(), 0, D3D11_MAP_READ, 0, &rb))) return false;

    const size_t outRowBytes = static_cast<size_t>(outW) * 4u;
    outRgba8.resize(outRowBytes * static_cast<size_t>(outH));
    for (int y = 0; y < outH; ++y) {
        std::memcpy(
            outRgba8.data() + static_cast<size_t>(y) * outRowBytes,
            static_cast<const uint8_t*>(rb.pData) + static_cast<size_t>(y) * rb.RowPitch,
            outRowBytes);
    }
    m_ctx->Unmap(m_stagingTex.Get(), 0);
    return true;
}

CrtMode D3D11Presenter::cycle_crt_mode() {
    int next = (m_crtMode.load(std::memory_order_relaxed) + 1) % 3;
    m_crtMode.store(next, std::memory_order_relaxed);
    return static_cast<CrtMode>(next);
}

void D3D11Presenter::set_crt_mode(CrtMode mode) {
    m_crtMode.store(static_cast<int>(mode), std::memory_order_relaxed);
}

CrtMode D3D11Presenter::crt_mode() const {
    return static_cast<CrtMode>(m_crtMode.load(std::memory_order_relaxed));
}

ViewportRect D3D11Presenter::active_viewport() const {
    return compute_viewport(
        m_latestW.load(std::memory_order_relaxed),
        m_latestH.load(std::memory_order_relaxed),
        m_outW.load(std::memory_order_relaxed),
        m_outH.load(std::memory_order_relaxed),
        1.2f);
}

bool D3D11Presenter::draw_current_frame(
    ID3D11RenderTargetView* rtv,
    int outW,
    int outH,
    int srcW,
    int srcH,
    CrtMode mode,
    const std::vector<HdQuadDraw>& quads,
    const std::string& subtitleUtf8,
    bool maskSubtitleBar) {
    if (!rtv || !m_srcSrv) return false;

    // Optional 4x HD Bucket-B composition pass (only when active quads exist)
    const bool useHdComposite = !quads.empty() && compose_hd_quads(srcW, srcH, quads);
    ID3D11ShaderResourceView* activeSrv = useHdComposite ? m_compSrv.Get() : m_srcSrv.Get();
    const float sampleW = useHdComposite ? static_cast<float>(srcW * 4) : static_cast<float>(srcW);
    const float sampleH = useHdComposite ? static_cast<float>(srcH * 4) : static_cast<float>(srcH);

    const float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    m_ctx->ClearRenderTargetView(rtv, clearColor);

    const ViewportRect vp = compute_viewport(srcW, srcH, outW, outH, 1.2f);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    auto* cb = static_cast<PresentCB*>(mapped.pData);
    cb->srcW = sampleW;
    cb->srcH = sampleH;
    cb->crtMode = static_cast<int32_t>(mode);
    cb->scanlineStrength = m_cfg.scanlineStrength;
    cb->maskStrength = m_cfg.maskStrength;
    cb->bloomStrength = m_cfg.bloomStrength;
    cb->logicalH = static_cast<float>(srcH);
    cb->isHd4x = useHdComposite ? 1 : 0;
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
    ID3D11SamplerState* samps[1] = {m_sampler.Get()};

    m_ctx->OMSetRenderTargets(1, rtvs, nullptr);
    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    m_ctx->RSSetViewports(1, &d3dVp);
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    m_ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, cbs);
    m_ctx->PSSetShaderResources(0, 1, srvs);
    m_ctx->PSSetSamplers(0, 1, samps);
    m_ctx->Draw(3, 0);

    // Optional high-resolution English FMV subtitle pass over lower safe zone of viewport
    if (!subtitleUtf8.empty() && ensure_subtitle_texture(subtitleUtf8, maskSubtitleBar)) {
        const float topFrac = maskSubtitleBar ? 0.72f : 0.78f;
        const float barFrac = maskSubtitleBar ? 0.28f : 0.20f;
        D3D11_VIEWPORT subVp{};
        subVp.TopLeftX = static_cast<float>(vp.x);
        subVp.TopLeftY = static_cast<float>(vp.y) + static_cast<float>(vp.h) * topFrac;
        subVp.Width = static_cast<float>(vp.w);
        subVp.Height = static_cast<float>(vp.h) * barFrac;
        subVp.MinDepth = 0.0f;
        subVp.MaxDepth = 1.0f;

        const float blendFactor[4] = {0, 0, 0, 0};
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

    ID3D11ShaderResourceView* nullSrv[1] = {nullptr};
    m_ctx->PSSetShaderResources(0, 1, nullSrv);
    return true;
}

void D3D11Presenter::present_thread_main() {
    timeBeginPeriod(1);
    const auto framePeriod = std::chrono::microseconds(1000000 / std::max(25, m_cfg.targetPresentHz));
    std::vector<uint8_t> uploadBuf;
    std::vector<HdQuadDraw> frameQuads;
    std::string frameSubtitle;
    bool frameSubMask = false;
    std::vector<uint8_t> dumpRgba;
    int curOutW = m_outW.load(std::memory_order_relaxed);
    int curOutH = m_outH.load(std::memory_order_relaxed);
    bool dumpDirReady = false;

    while (m_running.load(std::memory_order_acquire)) {
        const auto start = std::chrono::steady_clock::now();

        if (m_resizePending.exchange(false, std::memory_order_acq_rel)) {
            const int newW = m_pendingOutW.load(std::memory_order_relaxed);
            const int newH = m_pendingOutH.load(std::memory_order_relaxed);
            if (newW > 0 && newH > 0 && (newW != curOutW || newH != curOutH)) {
                apply_swapchain_resize(newW, newH);
                curOutW = newW;
                curOutH = newH;
            }
        }

        bool hasFrame = false;
        bool dirty = false;
        int srcW = 320, srcH = 200;
        int dumpIndex = -1;
        {
            std::lock_guard<std::mutex> lock(m_frameMutex);
            hasFrame = m_hasFrame;
            srcW = m_latestW.load(std::memory_order_relaxed);
            srcH = m_latestH.load(std::memory_order_relaxed);
            if (m_frameDirty && hasFrame) {
                uploadBuf = m_latestRgba;
                frameQuads = m_latestHdQuads;
                frameSubtitle = m_latestSubtitle;
                frameSubMask = m_latestSubMask;
                m_frameDirty = false;
                dirty = true;
            }
            if (hasFrame && m_pendingDumpIndex >= 0) {
                dumpIndex = m_pendingDumpIndex;
                m_pendingDumpIndex = -1;
            }
        }

        dumpRgba.clear();
        if (hasFrame && m_swapChain && m_rtv) {
            if (dirty && ensure_source_texture(srcW, srcH)) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(m_ctx->Map(m_srcTex.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    const size_t rowBytes = static_cast<size_t>(srcW) * 4u;
                    for (int y = 0; y < srcH; ++y) {
                        std::memcpy(
                            static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                            uploadBuf.data() + static_cast<size_t>(y) * rowBytes,
                            rowBytes);
                    }
                    m_ctx->Unmap(m_srcTex.Get(), 0);
                }
            }
            if (m_srcSrv) {
                draw_current_frame(
                    m_rtv.Get(), curOutW, curOutH, srcW, srcH, crt_mode(),
                    frameQuads, frameSubtitle, frameSubMask);
                if (dumpIndex >= 0) {
                    capture_backbuffer_rgba8(curOutW, curOutH, dumpRgba);
                }
                if (m_running.load(std::memory_order_acquire)) {
                    m_swapChain->Present(m_cfg.vsync ? 1 : 0, 0);
                }
            }
        }

        if (dumpIndex >= 0 && !dumpRgba.empty() && !m_cfg.qaDumpDir.empty()) {
            if (!dumpDirReady) {
                std::error_code ec;
                std::filesystem::create_directories(utf8_to_fs_path(m_cfg.qaDumpDir), ec);
                dumpDirReady = true;
            }
            write_rgba8_png(build_dump_file_path(m_cfg.qaDumpDir, dumpIndex), curOutW, curOutH, dumpRgba.data());
        }

        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (elapsed < framePeriod && m_running.load(std::memory_order_acquire)) {
            const DWORD waitMs = static_cast<DWORD>(
                std::chrono::duration_cast<std::chrono::milliseconds>(framePeriod - elapsed).count());
            if (waitMs > 0) {
                if (m_stopEvent) {
                    WaitForSingleObject(m_stopEvent, waitMs);
                } else {
                    std::this_thread::sleep_for(framePeriod - elapsed);
                }
            }
        }
    }

    timeEndPeriod(1);
}

bool D3D11Presenter::render_offscreen(
    const uint8_t* srcRgba8,
    int srcW,
    int srcH,
    CrtMode mode,
    std::vector<uint8_t>& outRgba8,
    const std::vector<HdQuadDraw>* hdQuads,
    const std::string* subtitleUtf8,
    bool maskSubtitleBar) {
    if (!srcRgba8 || srcW <= 0 || srcH <= 0) return false;
    std::lock_guard<std::mutex> lock(m_gpuMutex);
    if (!m_device || !m_rtv || !m_offscreenTex || !m_stagingTex) {
        m_lastError = "Offscreen presenter not initialized";
        return false;
    }
    if (!ensure_source_texture(srcW, srcH)) return false;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_ctx->Map(m_srcTex.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        m_lastError = "Map(m_srcTex) failed";
        return false;
    }
    const size_t srcRowBytes = static_cast<size_t>(srcW) * 4u;
    for (int y = 0; y < srcH; ++y) {
        std::memcpy(
            static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
            srcRgba8 + static_cast<size_t>(y) * srcRowBytes,
            srcRowBytes);
    }
    m_ctx->Unmap(m_srcTex.Get(), 0);

    const std::vector<HdQuadDraw> emptyQuads;
    const std::string emptySub;
    const int outW = m_outW.load(std::memory_order_relaxed);
    const int outH = m_outH.load(std::memory_order_relaxed);
    if (!draw_current_frame(
            m_rtv.Get(), outW, outH, srcW, srcH, mode,
            hdQuads ? *hdQuads : emptyQuads,
            subtitleUtf8 ? *subtitleUtf8 : emptySub,
            maskSubtitleBar)) {
        m_lastError = "draw_current_frame failed";
        return false;
    }

    m_ctx->CopyResource(m_stagingTex.Get(), m_offscreenTex.Get());

    D3D11_MAPPED_SUBRESOURCE rb{};
    if (FAILED(m_ctx->Map(m_stagingTex.Get(), 0, D3D11_MAP_READ, 0, &rb))) {
        m_lastError = "Map(m_stagingTex) failed";
        return false;
    }

    const size_t outRowBytes = static_cast<size_t>(outW) * 4u;
    outRgba8.resize(outRowBytes * static_cast<size_t>(outH));
    for (int y = 0; y < outH; ++y) {
        std::memcpy(
            outRgba8.data() + static_cast<size_t>(y) * outRowBytes,
            static_cast<const uint8_t*>(rb.pData) + static_cast<size_t>(y) * rb.RowPitch,
            outRowBytes);
    }
    m_ctx->Unmap(m_stagingTex.Get(), 0);
    return true;
}

} // namespace smzz

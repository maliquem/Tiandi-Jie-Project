#include "d3d11_presenter.h"

#include "png_writer.h"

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
    float pad0;
    float pad1;
};
static_assert(sizeof(PresentCB) == 32, "PresentCB must be 16-byte aligned");

// Embedded HLSL: sharp anti-shimmer pixel sampling + optional Trinitron Aperture Grille / Slot Mask CRT.
// Never blurs or upscales pixel art; preserves exact texel boundaries at 1080p and 4K.
static constexpr const char kShaderSource[] = R"HLSL(
cbuffer PresentCB : register(b0) {
    float2 uSrcSize;
    int    uCrtMode;
    float  uScanlineStrength;
    float  uMaskStrength;
    float  uBloomStrength;
    float2 uPad;
};

Texture2D    uFrameTex : register(t0);
SamplerState uLinear   : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    // Clockwise fullscreen triangle in D3D11 NDC: (-1,1) -> (3,1) -> (-1,-3)
    float2 pos = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? -3.0 : 1.0);
    o.pos = float4(pos, 0.0, 1.0);
    o.uv  = float2((pos.x + 1.0) * 0.5, (1.0 - pos.y) * 0.5);
    return o;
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
    float2 uv = SharpPixelUV(inp.uv, uSrcSize);
    float3 srgb = uFrameTex.Sample(uLinear, uv).rgb;

    if (uCrtMode == 0) {
        return float4(srgb, 1.0);
    }

    float3 lin = ToLinear(srgb);

    // Subtle horizontal phosphor glow in linear light (keeps pixel edges sharp).
    float2 dx = float2(1.0 / uSrcSize.x, 0.0);
    float3 leftLin  = ToLinear(uFrameTex.Sample(uLinear, uv - dx).rgb);
    float3 rightLin = ToLinear(uFrameTex.Sample(uLinear, uv + dx).rgb);
    float3 glow = (leftLin + rightLin) * 0.5;
    lin = lerp(lin, max(lin, glow), uBloomStrength);

    // 200-line CRT scanline beam profile: brighter texels slightly widen the beam.
    float scanPhase = frac(inp.uv.y * uSrcSize.y) - 0.5;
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
        // Aperture Grille (Trinitron vertical RGB phosphor stripes)
        int col = int(px.x) % 3;
        mask = (col == 0) ? float3(mHi, mLow, mLow)
             : (col == 1) ? float3(mLow, mHi, mLow)
                          : float3(mLow, mLow, mHi);
    } else {
        // Slot Mask (staggered RGB triad bricks)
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
    const int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return std::filesystem::path(utf8);
    std::wstring wide(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), needed);
    return std::filesystem::path(wide);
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

    Microsoft::WRL::ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
    hr = D3DCompile(
        kShaderSource, std::strlen(kShaderSource), "smzz_crt.hlsl",
        nullptr, nullptr, "VSMain", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &vsBlob, &errBlob);
    if (FAILED(hr)) {
        m_lastError = errBlob ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize())
                              : "VS compilation failed";
        return false;
    }

    errBlob.Reset();
    hr = D3DCompile(
        kShaderSource, std::strlen(kShaderSource), "smzz_crt.hlsl",
        nullptr, nullptr, "PSMain", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &psBlob, &errBlob);
    if (FAILED(hr)) {
        m_lastError = errBlob ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()), errBlob->GetBufferSize())
                              : "PS compilation failed";
        return false;
    }

    if (FAILED(m_device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs)) ||
        FAILED(m_device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps))) {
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

void D3D11Presenter::reset_gpu_objects() {
    m_srcSrv.Reset();
    m_srcTex.Reset();
    m_srcTexW = 0;
    m_srcTexH = 0;
    m_sampler.Reset();
    m_cb.Reset();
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
        // Fallback for older DWM environments if FLIP_DISCARD is rejected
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
            // Pump cross-thread SendMessages while waiting so DXGI Present() cannot deadlock WM_DESTROY.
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

void D3D11Presenter::submit_frame(const uint8_t* rgba8, int width, int height) {
    if (!rgba8 || width <= 0 || height <= 0) return;

    std::lock_guard<std::mutex> lock(m_frameMutex);
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    m_latestRgba.resize(bytes);
    std::memcpy(m_latestRgba.data(), rgba8, bytes);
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
    CrtMode mode) {
    if (!rtv || !m_srcSrv) return false;

    const float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    m_ctx->ClearRenderTargetView(rtv, clearColor);

    const ViewportRect vp = compute_viewport(srcW, srcH, outW, outH, 1.2f);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(m_ctx->Map(m_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
    auto* cb = static_cast<PresentCB*>(mapped.pData);
    cb->srcW = static_cast<float>(srcW);
    cb->srcH = static_cast<float>(srcH);
    cb->crtMode = static_cast<int32_t>(mode);
    cb->scanlineStrength = m_cfg.scanlineStrength;
    cb->maskStrength = m_cfg.maskStrength;
    cb->bloomStrength = m_cfg.bloomStrength;
    cb->pad0 = 0.0f;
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
    ID3D11ShaderResourceView* srvs[1] = {m_srcSrv.Get()};
    ID3D11SamplerState* samps[1] = {m_sampler.Get()};

    m_ctx->OMSetRenderTargets(1, rtvs, nullptr);
    m_ctx->RSSetViewports(1, &d3dVp);
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_vs.Get(), nullptr, 0);
    m_ctx->PSSetShader(m_ps.Get(), nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, cbs);
    m_ctx->PSSetShaderResources(0, 1, srvs);
    m_ctx->PSSetSamplers(0, 1, samps);

    m_ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrv[1] = {nullptr};
    m_ctx->PSSetShaderResources(0, 1, nullSrv);
    return true;
}

void D3D11Presenter::present_thread_main() {
    timeBeginPeriod(1);
    const auto framePeriod = std::chrono::microseconds(1000000 / std::max(25, m_cfg.targetPresentHz));
    std::vector<uint8_t> uploadBuf;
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
                draw_current_frame(m_rtv.Get(), curOutW, curOutH, srcW, srcH, crt_mode());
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
    std::vector<uint8_t>& outRgba8) {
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

    const int outW = m_outW.load(std::memory_order_relaxed);
    const int outH = m_outH.load(std::memory_order_relaxed);
    if (!draw_current_frame(m_rtv.Get(), outW, outH, srcW, srcH, mode)) {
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

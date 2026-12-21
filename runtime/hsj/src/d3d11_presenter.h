#pragma once

#include "config.h"
#include "hd_texture_pack.h"
#include "overlay_menu.h"
#include "pixel_math.h"
#include "png_writer.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace hsj {

// Computes mean absolute luma difference in [0.0, 1.0] across a coarse stride grid of two BGRA8 buffers.
float compute_coarse_luma_diff(
    const uint8_t* prevBgra8,
    const uint8_t* currBgra8,
    int width,
    int height,
    int strideBytes = 0);

class D3D11Presenter {
public:
    D3D11Presenter() = default;
    ~D3D11Presenter();

    D3D11Presenter(const D3D11Presenter&) = delete;
    D3D11Presenter& operator=(const D3D11Presenter&) = delete;

    // Initializes swapchain presenter (or offscreen presenter if cfg.headless) and starts the 60 Hz thread.
    bool init_window(HWND hwnd, const RuntimeConfig& cfg, std::function<void()> onExitAfterDumps = nullptr);

    // Initializes a headless offscreen D3D11 device (hardware with WARP fallback) with zero windows (for unit tests).
    bool init_offscreen(int outW, int outH, const RuntimeConfig& cfg);

    void shutdown();

    // Loader-lock-safe signal telling the present thread to exit without joining or touching COM.
    void request_stop();

    // Thread-safe BGRA8 frame submission (called from IDirectDrawSurface4 Flip / Blt / Unlock or HsjNative).
    void submit_frame_bgra8(
        const uint8_t* bgra8,
        int width,
        int height,
        const std::string* subtitleUtf8 = nullptr,
        bool maskSubtitleBar = false,
        const std::vector<HdQuadDraw>* hdQuads = nullptr,
        bool isNewLogicTick = true,
        float subPixelOffsetX = 0.0f,
        float subPixelOffsetY = 0.0f,
        const uint8_t* fgBgra8 = nullptr);

    HANDLE present_ready_event() const { return m_presentReadyEvent; }

    void resize(int outW, int outH);

    CrtMode cycle_crt_mode();
    void set_crt_mode(CrtMode mode);
    CrtMode crt_mode() const;

    void set_motion_interp(bool enabled);
    bool motion_interp() const;

    void set_vsync(bool enabled);
    void set_target_present_hz(int hz);
    void set_hd2d_enabled(bool enabled);
    void set_fmv_subtitles_enabled(bool enabled);

    void set_crt_params(
        float scanlineStrength,
        float maskStrength,
        float bloomStrength,
        float crtSharpness,
        float crtCurvature,
        float crtBrightness);

    void update_overlay_menu(OverlayMenu& menu, int outW, int outH);
    void clear_overlay_menu();

    void active_geometry(ViewportRect& outVp, int& outLogW, int& outLogH) const;
    int active_logical_width() const { return m_latestW.load(std::memory_order_relaxed); }
    int active_logical_height() const { return m_latestH.load(std::memory_order_relaxed); }

    // Headless offscreen render + readback (returns top-down BGRA8 of size outW * outH * 4).
    bool render_offscreen_bgra8(
        const uint8_t* srcBgra8,
        int srcW,
        int srcH,
        CrtMode mode,
        std::vector<uint8_t>& outBgra8,
        const std::string* subtitleUtf8 = nullptr,
        bool maskSubtitleBar = false,
        const std::vector<HdQuadDraw>* hdQuads = nullptr,
        float temporalAlpha = 1.0f,
        float subPixelOffsetX = 0.0f,
        float subPixelOffsetY = 0.0f,
        const uint8_t* fgBgra8 = nullptr);

    std::string last_error() const { return m_lastError; }
    bool is_warp() const { return m_isWarp; }
    int dumped_frame_count() const { return m_writtenDumps.load(std::memory_order_acquire); }

private:
    struct CachedGpuHdPic {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> hdTex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> hdSrv;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> refTex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> refSrv;
        size_t gpuBytes = 0;
    };

    struct OverlayGpuSnapshot {
        bool visible = false;
        int dstX = 0;
        int dstY = 0;
        int texW = 0;
        int texH = 0;
        uint64_t generation = 0;
        std::shared_ptr<const std::vector<uint8_t>> bgra8;
    };

    bool create_device_and_shaders();
    bool ensure_source_texture(int srcW, int srcH);
    bool upload_dynamic_bgra8(ID3D11Texture2D* tex, const uint8_t* bgra8, int width, int height);
    bool ensure_composite_target(int compW, int compH);
    bool ensure_subtitle_texture(const std::string& subtitleUtf8, bool maskBottomBar);
    bool ensure_menu_texture(const OverlayGpuSnapshot& snap);
    bool ensure_staging_texture(int outW, int outH);
    CachedGpuHdPic* get_or_upload_hd_pic(const HdPictureData& pic);
    bool compose_hd_quads(int srcW, int srcH, ID3D11ShaderResourceView* base1xSrv, const std::vector<HdQuadDraw>& quads);
    bool create_swapchain_rtv();
    bool create_offscreen_targets(int outW, int outH);
    void apply_swapchain_resize(int outW, int outH);
    bool capture_target_bgra8(ID3D11Texture2D* tex, int outW, int outH, std::vector<uint8_t>& outBgra8);
    bool draw_current_frame(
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
        bool hasFgTex);
    void reset_gpu_objects();
    void present_thread_main();

    RuntimeConfig m_cfg{};
    HWND m_hwnd = nullptr;
    DWORD m_hwndThreadId = 0;
    HANDLE m_stopEvent = nullptr;
    HANDLE m_frameReadyEvent = nullptr;
    HANDLE m_presentReadyEvent = nullptr;
    bool m_headlessOffscreen = false;
    bool m_isWarp = false;
    std::string m_lastError;
    std::function<void()> m_onExitAfterDumps;

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_ctx;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_rtv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_offscreenTex;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_stagingTex;
    int m_stagingW = 0;
    int m_stagingH = 0;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_hdVs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_hdPs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_subPs;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_hdCb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_pointSampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_alphaBlend;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_srcTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_srcSrv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_prevSrcTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_prevSrcSrv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_fgTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_fgSrv;
    int m_srcTexW = 0;
    int m_srcTexH = 0;
    bool m_hasPrevSrc = false;
    std::vector<uint8_t> m_offscreenPrevBgra;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_compTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_compRtv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_compSrv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_prevCompTex;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_prevCompRtv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_prevCompSrv;
    int m_compW = 0;
    int m_compH = 0;
    bool m_currIsHd4x = false;
    bool m_prevIsHd4x = false;
    bool m_lastCompHdAllowed = true;

    std::unordered_map<uint64_t, CachedGpuHdPic> m_gpuHdCache;
    size_t m_gpuHdCacheBytes = 0;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_subTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_subSrv;
    std::string m_cachedSubText;
    bool m_cachedSubMask = false;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_menuTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_menuSrv;
    int m_menuTexW = 0;
    int m_menuTexH = 0;
    uint64_t m_uploadedMenuGen = 0;
    mutable std::mutex m_menuMutex;
    OverlayGpuSnapshot m_menuSnapshot;
    uint64_t m_submittedMenuGen = 0;
    bool m_submittedMenuVisible = false;

    mutable std::mutex m_frameMutex;
    std::vector<uint8_t> m_latestBgra;
    std::vector<uint8_t> m_latestFgBgra;
    std::vector<HdQuadDraw> m_latestHdQuads;
    std::string m_latestSubtitle;
    bool m_latestSubMask = false;
    float m_latestSubPixelX = 0.0f;
    float m_latestSubPixelY = 0.0f;
    std::atomic<int> m_latestW{640};
    std::atomic<int> m_latestH{480};
    bool m_frameDirty = false;
    bool m_hasFrame = false;
    bool m_pendingLogicTick = false;
    uint64_t m_submittedCount = 0;
    int m_scheduledDumps = 0;
    int m_pendingDumpCount = 0;
    int m_nextDumpIndex = 0;
    std::atomic<int> m_writtenDumps{0};
    std::vector<QaDumpFrameEntry> m_manifestFrames;

    mutable std::mutex m_gpuMutex;
    std::atomic<int> m_outW{1920};
    std::atomic<int> m_outH{1080};
    std::atomic<int> m_pendingOutW{1920};
    std::atomic<int> m_pendingOutH{1080};
    std::atomic<bool> m_resizePending{false};
    std::atomic<int> m_crtMode{static_cast<int>(CrtMode::Lottes)};
    std::atomic<bool> m_motionInterp{true};
    std::atomic<bool> m_vsync{true};
    std::atomic<int> m_targetPresentHz{60};
    std::atomic<bool> m_hd2dEnabled{true};
    std::atomic<bool> m_fmvSubtitlesEnabled{true};
    std::atomic<float> m_scanlineStrength{0.35f};
    std::atomic<float> m_maskStrength{0.25f};
    std::atomic<float> m_bloomStrength{0.08f};
    std::atomic<float> m_crtSharpness{3.0f};
    std::atomic<float> m_crtCurvature{0.00f};
    std::atomic<float> m_crtBrightness{1.00f};
    std::atomic<bool> m_running{false};
    std::thread m_presentThread;
};

} // namespace hsj

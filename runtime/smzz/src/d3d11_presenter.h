#pragma once

#include "config.h"
#include "hd_2d.h"
#include "overlay_menu.h"
#include "pixel_math.h"
#include "png_writer.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace smzz {

// Computes mean absolute luma difference in [0.0, 1.0] across a coarse stride grid of two RGBA8 buffers.
float compute_coarse_luma_diff(
    const uint8_t* prevRgba8,
    const uint8_t* currRgba8,
    int width,
    int height,
    int strideBytes = 0);

class D3D11Presenter {
public:
    D3D11Presenter() = default;
    ~D3D11Presenter();

    D3D11Presenter(const D3D11Presenter&) = delete;
    D3D11Presenter& operator=(const D3D11Presenter&) = delete;

    // Initializes swapchain presenter attached to a game window and starts the 60 Hz present thread.
    bool init_window(HWND hwnd, const RuntimeConfig& cfg);

    // Initializes a headless offscreen D3D11 device (hardware with WARP fallback) with zero windows.
    bool init_offscreen(int outW, int outH, const RuntimeConfig& cfg);

    void shutdown();

    // Loader-lock-safe signal telling the present thread to exit without joining or touching COM.
    void request_stop();

    // Thread-safe RGBA8 frame submission (typically called from StretchDIBits or BinkBufferBlit hook).
    void submit_frame(
        const uint8_t* rgba8,
        int width,
        int height,
        const std::vector<HdQuadDraw>* hdQuads = nullptr,
        const std::string* subtitleUtf8 = nullptr,
        bool maskSubtitleBar = false,
        const FrameMotionMeta* motionMeta = nullptr);

    // Non-blocking resize request applied on the present thread before the next draw.
    void resize(int outW, int outH);

    // Cycles CRT preset (Off -> Lottes -> LottesAperture -> Off).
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

    // Returns the active non-stretched PAR 1:1.2 viewport inside the current output dimensions.
    ViewportRect active_viewport() const;

    // Headless offscreen render + readback (returns top-down RGBA8 of size outW * outH * 4).
    bool render_offscreen(
        const uint8_t* srcRgba8,
        int srcW,
        int srcH,
        CrtMode mode,
        std::vector<uint8_t>& outRgba8,
        const std::vector<HdQuadDraw>* hdQuads = nullptr,
        const std::string* subtitleUtf8 = nullptr,
        bool maskSubtitleBar = false,
        float temporalAlpha = 1.0f,
        const FrameMotionMeta* motionMeta = nullptr);

    std::string last_error() const { return m_lastError; }
    bool is_warp() const { return m_isWarp; }

private:
    struct CachedGpuHdPic {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> hdTex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> hdSrv;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> refTex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> refSrv;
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
    bool upload_dynamic_rgba8(ID3D11Texture2D* tex, const uint8_t* rgba8, int width, int height);
    bool ensure_composite_target(int compW, int compH);
    bool ensure_staging_texture(int outW, int outH);
    bool create_swapchain_rtv();
    bool create_offscreen_targets(int outW, int outH);
    void apply_swapchain_resize(int outW, int outH);
    bool capture_backbuffer_rgba8(int outW, int outH, std::vector<uint8_t>& outRgba8);
    CachedGpuHdPic* get_or_upload_hd_pic(const HdPictureData& pic);
    bool ensure_subtitle_texture(const std::string& subtitleUtf8, bool maskBottomBar);
    bool ensure_menu_texture(const OverlayGpuSnapshot& snap);
    bool compose_hd_quads(
        int srcW,
        int srcH,
        ID3D11ShaderResourceView* base1xSrv,
        const std::vector<HdQuadDraw>& quads);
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
        int camDeltaX,
        int camDeltaY);
    void reset_gpu_objects();
    void present_thread_main();

    RuntimeConfig m_cfg{};
    HWND m_hwnd = nullptr;
    DWORD m_hwndThreadId = 0;
    HANDLE m_stopEvent = nullptr;
    bool m_isWarp = false;
    std::string m_lastError;

    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_ctx;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> m_swapChain;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_rtv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_offscreenTex;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_stagingTex;
    int m_stagingW = 0;
    int m_stagingH = 0;

    // Main sharp/CRT pass & output-resolution sub-pixel motion reconstruction
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_pointSampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_alphaBlend;

    // 4x HD composite & RGB555 occlusion pass (double-buffered per logic tick)
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_hdVs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_hdPs;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_hdCb;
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

    // High-res FMV subtitle & F1/Home overlay menu passes
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_subPs;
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

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_srcTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_srcSrv;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_prevSrcTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_prevSrcSrv;
    int m_srcTexW = 0;
    int m_srcTexH = 0;
    bool m_hasPrevSrc = false;
    std::vector<uint8_t> m_offscreenPrevRgba;
    FrameMotionMeta m_offscreenPrevMeta{};

    mutable std::mutex m_frameMutex;
    std::vector<uint8_t> m_latestRgba;
    std::vector<HdQuadDraw> m_latestHdQuads;
    std::string m_latestSubtitle;
    bool m_latestSubMask = false;
    FrameMotionMeta m_latestMeta{};
    std::atomic<int> m_latestW{320};
    std::atomic<int> m_latestH{200};
    bool m_frameDirty = false;
    bool m_hasFrame = false;
    uint64_t m_submittedCount = 0;
    int m_dumpedCount = 0;
    int m_pendingDumpIndex = -1;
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

} // namespace smzz

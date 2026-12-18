#pragma once

#include "config.h"
#include "pixel_math.h"
#include "png_writer.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ychjl {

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

    // Thread-safe BGRA8 frame submission (called from IDirectDrawSurface4 Flip / Blt / Unlock).
    void submit_frame_bgra8(
        const uint8_t* bgra8,
        int width,
        int height,
        const std::string* subtitleUtf8 = nullptr,
        bool maskSubtitleBar = false);

    void resize(int outW, int outH);

    CrtMode cycle_crt_mode();
    void set_crt_mode(CrtMode mode);
    CrtMode crt_mode() const;

    ViewportRect active_viewport() const;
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
        bool maskSubtitleBar = false);

    std::string last_error() const { return m_lastError; }
    bool is_warp() const { return m_isWarp; }
    int dumped_frame_count() const { return m_writtenDumps.load(std::memory_order_acquire); }

private:
    bool create_device_and_shaders();
    bool ensure_source_texture(int srcW, int srcH);
    bool ensure_subtitle_texture(const std::string& subtitleUtf8, bool maskBottomBar);
    bool ensure_staging_texture(int outW, int outH);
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
        bool maskSubtitleBar);
    void reset_gpu_objects();
    void present_thread_main();

    RuntimeConfig m_cfg{};
    HWND m_hwnd = nullptr;
    DWORD m_hwndThreadId = 0;
    HANDLE m_stopEvent = nullptr;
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
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_subPs;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    Microsoft::WRL::ComPtr<ID3D11BlendState> m_alphaBlend;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_srcTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_srcSrv;
    int m_srcTexW = 0;
    int m_srcTexH = 0;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_subTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_subSrv;
    std::string m_cachedSubText;
    bool m_cachedSubMask = false;

    mutable std::mutex m_frameMutex;
    std::vector<uint8_t> m_latestBgra;
    std::string m_latestSubtitle;
    bool m_latestSubMask = false;
    std::atomic<int> m_latestW{640};
    std::atomic<int> m_latestH{480};
    bool m_frameDirty = false;
    bool m_hasFrame = false;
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
    std::atomic<int> m_crtMode{static_cast<int>(CrtMode::ApertureGrille)};
    std::atomic<bool> m_running{false};
    std::thread m_presentThread;
};

} // namespace ychjl

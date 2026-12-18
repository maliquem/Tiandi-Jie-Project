#pragma once

#include "config.h"
#include "pixel_math.h"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace smzz {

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

    // Thread-safe RGBA8 frame submission (typically called from StretchDIBits hook at 25 Hz).
    void submit_frame(const uint8_t* rgba8, int width, int height);

    // Non-blocking resize request applied on the present thread before the next draw.
    void resize(int outW, int outH);

    // Cycles CRT preset (Off -> ApertureGrille -> SlotMask -> Off).
    CrtMode cycle_crt_mode();
    void set_crt_mode(CrtMode mode);
    CrtMode crt_mode() const;

    // Returns the active non-stretched PAR 1:1.2 viewport inside the current output dimensions.
    ViewportRect active_viewport() const;

    // Headless offscreen render + readback (returns top-down RGBA8 of size outW * outH * 4).
    bool render_offscreen(
        const uint8_t* srcRgba8,
        int srcW,
        int srcH,
        CrtMode mode,
        std::vector<uint8_t>& outRgba8);

    std::string last_error() const { return m_lastError; }
    bool is_warp() const { return m_isWarp; }

private:
    bool create_device_and_shaders();
    bool ensure_source_texture(int srcW, int srcH);
    bool ensure_staging_texture(int outW, int outH);
    bool create_swapchain_rtv();
    bool create_offscreen_targets(int outW, int outH);
    void apply_swapchain_resize(int outW, int outH);
    bool capture_backbuffer_rgba8(int outW, int outH, std::vector<uint8_t>& outRgba8);
    bool draw_current_frame(ID3D11RenderTargetView* rtv, int outW, int outH, int srcW, int srcH, CrtMode mode);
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

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_cb;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_sampler;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_srcTex;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_srcSrv;
    int m_srcTexW = 0;
    int m_srcTexH = 0;

    mutable std::mutex m_frameMutex;
    std::vector<uint8_t> m_latestRgba;
    std::atomic<int> m_latestW{320};
    std::atomic<int> m_latestH{200};
    bool m_frameDirty = false;
    bool m_hasFrame = false;
    uint64_t m_submittedCount = 0;
    int m_dumpedCount = 0;
    int m_pendingDumpIndex = -1;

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

} // namespace smzz

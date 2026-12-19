#include "config.h"
#include "d3d11_presenter.h"
#include "native/field_scene.h"
#include "native/title_scene.h"
#include "pixel_math.h"
#include "runtime_util.h"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

struct AppState {
    hsj::RuntimeConfig cfg{};
    std::string gameRootA;
    std::string exeDirA;
    HWND hwnd = nullptr;
    hsj::D3D11Presenter presenter;
    hsj::TitleScene titleScene;
    hsj::FieldScene fieldScene;
    bool inField = false;
    bool clockNeedsReset = false;
    bool isFullscreen = false;
    WINDOWPLACEMENT savedPlacement{};
    bool running = true;

    bool init_title_fallback() {
        inField = false;
        hsj::RuntimeConfig tCfg = cfg;
        tCfg.qaSkipIntro = true;
        tCfg.qaScene = "title";
        if (!titleScene.init(tCfg, gameRootA, exeDirA, hwnd)) {
            hsj::RuntimeLogger::instance().logf("HsjNative TitleScene recovery failed: %s", titleScene.last_error().c_str());
            running = false;
            PostQuitMessage(1);
            return false;
        }
        clockNeedsReset = true;
        return true;
    }

    bool enter_field(const std::string& tsfRelPath) {
        titleScene.clear_transition_requests();
        titleScene.shutdown();
        if (!fieldScene.init(cfg, gameRootA, exeDirA, hwnd, tsfRelPath)) {
            hsj::RuntimeLogger::instance().logf("HsjNative FieldScene init failed: %s", fieldScene.last_error().c_str());
            fieldScene.shutdown();
            init_title_fallback();
            return false;
        }
        inField = true;
        clockNeedsReset = true;
        return true;
    }

    bool return_to_title() {
        fieldScene.shutdown();
        return init_title_fallback();
    }
};

LRESULT CALLBACK NativeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        st = static_cast<AppState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        return TRUE;
    }

    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE:
            if (!st->cfg.headless && wParam != SIZE_MINIMIZED) {
                const int w = LOWORD(lParam);
                const int h = HIWORD(lParam);
                if (w > 0 && h > 0) st->presenter.resize(w, h);
            }
            return 0;

        case WM_KEYDOWN:
            if (wParam == VK_F11) {
                hsj::toggle_borderless_fullscreen(hwnd, st->cfg.headless, st->isFullscreen, st->savedPlacement);
                return 0;
            }
            if (wParam == VK_F9) {
                st->presenter.cycle_crt_mode();
                return 0;
            }
            if (st->inField) {
                st->fieldScene.on_key_down(static_cast<int>(wParam));
                if (st->fieldScene.return_to_title_requested()) {
                    st->return_to_title();
                }
            } else {
                st->titleScene.on_key_down(static_cast<int>(wParam));
                if (st->titleScene.new_game_started()) {
                    st->enter_field("Save/NewGame.TSF");
                } else if (!st->titleScene.selected_save_rel_path().empty()) {
                    st->enter_field(st->titleScene.selected_save_rel_path());
                } else if (st->titleScene.quit_requested()) {
                    st->running = false;
                    PostQuitMessage(0);
                }
            }
            return 0;

        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN: {
            hsj::ViewportRect vp{};
            int logW = hsj::kOriginalWidth;
            int logH = hsj::kOriginalHeight;
            st->presenter.active_geometry(vp, logW, logH);
            const hsj::Point2i eng = hsj::remap_mouse_to_engine(
                GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), vp, logW, logH);
            if (st->inField) {
                if (msg == WM_MOUSEMOVE) {
                    st->fieldScene.on_mouse_move(eng.x, eng.y);
                } else {
                    st->fieldScene.on_mouse_click(eng.x, eng.y, msg == WM_RBUTTONDOWN);
                    if (st->fieldScene.return_to_title_requested()) {
                        st->return_to_title();
                    }
                }
            } else {
                if (msg == WM_MOUSEMOVE) {
                    st->titleScene.on_mouse_move(eng.x, eng.y);
                } else {
                    st->titleScene.on_mouse_click(eng.x, eng.y, msg == WM_RBUTTONDOWN);
                    if (st->titleScene.new_game_started()) {
                        st->enter_field("Save/NewGame.TSF");
                    } else if (!st->titleScene.selected_save_rel_path().empty()) {
                        st->enter_field(st->titleScene.selected_save_rel_path());
                    } else if (st->titleScene.quit_requested()) {
                        st->running = false;
                        PostQuitMessage(0);
                    }
                }
            }
            return 0;
        }

        case WM_CLOSE:
            st->running = false;
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            st->running = false;
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

std::string resolve_game_root(const std::string& exeDir) {
    namespace fs = std::filesystem;
    const fs::path exeP(hsj::utf8_to_wstring(exeDir));
    const fs::path parent = exeP.parent_path();
    if (!parent.empty() && fs::exists(parent / L"Multimedia" / L"Sys" / L"Sys.DAT")) {
        return hsj::wide_to_utf8(parent.wstring());
    }
    if (fs::exists(exeP / L"Multimedia" / L"Sys" / L"Sys.DAT")) {
        return exeDir;
    }
    return parent.empty() ? exeDir : hsj::wide_to_utf8(parent.wstring());
}

} // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    wchar_t exePathW[MAX_PATH] = {};
    const DWORD exeLen = GetModuleFileNameW(nullptr, exePathW, static_cast<DWORD>(std::size(exePathW)));
    const std::wstring exeFullW = (exeLen > 0u && exeLen < std::size(exePathW))
                                      ? std::wstring(exePathW, exeLen)
                                      : std::wstring{};
    const size_t slash = exeFullW.find_last_of(L"\\/");
    const std::wstring exeDirW = (slash == std::wstring::npos) ? std::wstring{} : exeFullW.substr(0, slash);
    const std::string exeDirA = hsj::wide_to_utf8(exeDirW);
    const std::string gameRootA = resolve_game_root(exeDirA);

    const wchar_t* cmdLineW = GetCommandLineW();
    AppState state{};
    state.cfg = hsj::load_runtime_config(exeDirW + L"\\hsj_runtime.ini", cmdLineW ? cmdLineW : L"");
    state.gameRootA = gameRootA;
    state.exeDirA = exeDirA;

    if (!state.cfg.logFile.empty()) {
        std::wstring logW = hsj::utf8_to_wstring(state.cfg.logFile);
        const bool isAbs = (logW.size() >= 2 && logW[1] == L':') ||
                           (logW.size() >= 2 && logW[0] == L'\\' && logW[1] == L'\\');
        if (!isAbs && !exeDirW.empty()) {
            logW = exeDirW + L"\\" + logW;
        }
        hsj::RuntimeLogger::instance().set_log_path(logW);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &NativeWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = L"HsjNativeWindowClass";
    if (!RegisterClassExW(&wc)) {
        return 1;
    }

    DWORD exStyle = 0;
    DWORD style = WS_OVERLAPPEDWINDOW;
    int winX = CW_USEDEFAULT, winY = CW_USEDEFAULT;
    int winW = std::max(640, state.cfg.windowWidth);
    int winH = std::max(480, state.cfg.windowHeight);

    if (state.cfg.headless) {
        exStyle = WS_EX_NOACTIVATE;
        style = WS_POPUP;
        winX = 0;
        winY = 0;
    } else {
        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(MONITORINFO);
        GetMonitorInfoW(mon, &mi);
        const int workW = mi.rcWork.right - mi.rcWork.left;
        const int workH = mi.rcWork.bottom - mi.rcWork.top;
        RECT adj{0, 0, std::min(winW, workW), std::min(winH, workH)};
        AdjustWindowRect(&adj, WS_OVERLAPPEDWINDOW | WS_VISIBLE, FALSE);
        const int restW = std::min(static_cast<int>(adj.right - adj.left), workW);
        const int restH = std::min(static_cast<int>(adj.bottom - adj.top), workH);
        const int restX = mi.rcWork.left + std::max(0, (workW - restW) / 2);
        const int restY = mi.rcWork.top + std::max(0, (workH - restH) / 2);

        if (state.cfg.fullscreen) {
            style = WS_POPUP | WS_VISIBLE;
            winX = mi.rcMonitor.left;
            winY = mi.rcMonitor.top;
            winW = mi.rcMonitor.right - mi.rcMonitor.left;
            winH = mi.rcMonitor.bottom - mi.rcMonitor.top;
            state.isFullscreen = true;
            state.savedPlacement.length = sizeof(WINDOWPLACEMENT);
            state.savedPlacement.showCmd = SW_SHOWNORMAL;
            state.savedPlacement.rcNormalPosition = RECT{restX, restY, restX + restW, restY + restH};
        } else {
            style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
            winW = restW;
            winH = restH;
            winX = restX;
            winY = restY;
        }
    }

    const wchar_t* titleW = (hsj::lower_ascii(state.cfg.language) == "zh")
                                ? L"\u5929\u5730\u52AB\u5916\u50B3\uFF1A\u5BEB\u795E\u7D50"
                                : L"Tiandi Jie Gaiden: Huan Shen Jie";
    HWND hwnd = CreateWindowExW(
        exStyle, wc.lpszClassName, titleW, style,
        winX, winY, winW, winH, nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        return 1;
    }
    state.hwnd = hwnd;

    const std::string sceneLow = hsj::lower_ascii(state.cfg.qaScene);
    const bool startInField = (sceneLow == "field" || sceneLow == "dialogue" ||
                               sceneLow == "camp_status" || sceneLow == "camp_items" ||
                               sceneLow == "camp_souls" || sceneLow == "camp_alchemy" ||
                               sceneLow == "camp_save" || sceneLow == "shop" ||
                               sceneLow == "battle" || sceneLow == "battle_skill" ||
                               sceneLow == "battle_victory" || !state.cfg.qaMap.empty());
    if (startInField) {
        if (!state.fieldScene.init(state.cfg, gameRootA, exeDirA, hwnd, "Save/NewGame.TSF")) {
            hsj::RuntimeLogger::instance().logf("HsjNative FieldScene init failed: %s", state.fieldScene.last_error().c_str());
            DestroyWindow(hwnd);
            return 2;
        }
        state.inField = true;
    } else {
        if (!state.titleScene.init(state.cfg, gameRootA, exeDirA, hwnd)) {
            hsj::RuntimeLogger::instance().logf("HsjNative TitleScene init failed: %s", state.titleScene.last_error().c_str());
            DestroyWindow(hwnd);
            return 2;
        }
        state.inField = false;
    }

    auto onExitAfterDumps = [hwnd]() {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    };
    if (!state.presenter.init_window(hwnd, state.cfg, onExitAfterDumps)) {
        hsj::RuntimeLogger::instance().logf("HsjNative D3D11Presenter init failed: %s", state.presenter.last_error().c_str());
        state.fieldScene.shutdown();
        state.titleScene.shutdown();
        DestroyWindow(hwnd);
        return 3;
    }

    hsj::RuntimeLogger::instance().logf(
        "HsjNative started: root='%s' lang=%s hd2d=%d ws=%d crt=%s headless=%d qa_scene='%s' qa_map='%s' qa_eve_group=%d qa_movie='%s'",
        gameRootA.c_str(), state.cfg.language.c_str(), state.cfg.hd2d ? 1 : 0, state.cfg.widescreen ? 1 : 0,
        hsj::crt_mode_name(state.cfg.crtMode), state.cfg.headless ? 1 : 0,
        state.cfg.qaScene.c_str(), state.cfg.qaMap.c_str(), state.cfg.qaEveGroup, state.cfg.qaMovie.c_str());

    // Submit initial frame immediately so headless QA dumps start on frame 0 without delay.
    hsj::TitleFrameOutput frameOut{};
    if (state.inField) state.fieldScene.render(frameOut);
    else state.titleScene.render(frameOut);
    if (frameOut.bgra8) {
        state.presenter.submit_frame_bgra8(
            frameOut.bgra8, frameOut.width, frameOut.height,
            frameOut.subtitleUtf8, frameOut.maskSubtitleBar, frameOut.hdQuads);
    }

    constexpr auto kLogicStep = std::chrono::milliseconds(40); // 25 Hz fixed logic tick
    auto prevTime = std::chrono::steady_clock::now();
    std::chrono::nanoseconds accum{0};

    MSG msg{};
    while (state.running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                state.running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!state.running) break;

        if (state.cfg.qaExitAfterDumps > 0 &&
            state.presenter.dumped_frame_count() >= state.cfg.qaExitAfterDumps) {
            state.running = false;
            break;
        }

        if (state.clockNeedsReset) {
            prevTime = std::chrono::steady_clock::now();
            accum = std::chrono::nanoseconds{0};
            state.clockNeedsReset = false;
        }

        const auto now = std::chrono::steady_clock::now();
        auto dt = now - prevTime;
        prevTime = now;
        if (dt > std::chrono::milliseconds(200)) dt = std::chrono::milliseconds(200);
        accum += dt;

        bool ticked = false;
        while (accum >= kLogicStep) {
            if (state.inField) {
                state.fieldScene.step_tick_25hz();
                if (state.fieldScene.return_to_title_requested()) {
                    state.return_to_title();
                }
            } else {
                state.titleScene.step_tick_25hz();
                if (state.titleScene.new_game_started()) {
                    state.enter_field("Save/NewGame.TSF");
                } else if (!state.titleScene.selected_save_rel_path().empty()) {
                    state.enter_field(state.titleScene.selected_save_rel_path());
                }
            }
            if (state.clockNeedsReset) {
                prevTime = std::chrono::steady_clock::now();
                accum = std::chrono::nanoseconds{0};
                state.clockNeedsReset = false;
                ticked = true;
                break;
            }
            accum -= kLogicStep;
            ticked = true;
        }

        if (ticked) {
            if (state.inField) state.fieldScene.render(frameOut);
            else state.titleScene.render(frameOut);
            if (frameOut.bgra8) {
                state.presenter.submit_frame_bgra8(
                    frameOut.bgra8, frameOut.width, frameOut.height,
                    frameOut.subtitleUtf8, frameOut.maskSubtitleBar, frameOut.hdQuads);
            }
        }
        Sleep(4);
    }

    state.presenter.shutdown();
    state.fieldScene.shutdown();
    state.titleScene.shutdown();
    return 0;
}

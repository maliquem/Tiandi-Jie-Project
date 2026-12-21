#include "config.h"
#include "d3d11_presenter.h"
#include "input_mapper.h"
#include "native/field_scene.h"
#include "native/title_scene.h"
#include "overlay_menu.h"
#include "pixel_math.h"
#include "runtime_util.h"

#include <windows.h>
#include <windowsx.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

struct AppState {
    hsj::RuntimeConfig cfg{};
    std::string gameRootA;
    std::string exeDirA;
    std::wstring iniPathW;
    HWND hwnd = nullptr;
    hsj::D3D11Presenter presenter;
    hsj::OverlayMenu overlayMenu;
    hsj::TitleScene titleScene;
    hsj::FieldScene fieldScene;
    bool inField = false;
    bool clockNeedsReset = false;
    bool inputDirty = false;
    bool isBorderless = false;
    bool iniSavePending = false;
    WINDOWPLACEMENT savedPlacement{};
    bool running = true;
    hsj::XInputGamepad gamepad;
    uint64_t lastPadPollMs = 0u;
    int virtualClientX = 960;
    int virtualClientY = 540;
    bool swallowNextLButtonUp = false;
    bool swallowNextRButtonUp = false;
    std::array<bool, hsj::kMaxControlActions> prevPadActionDown{};

    void release_active_pad_actions() {
        size_t actCnt = 0;
        const hsj::ActionDef* defs = hsj::get_action_defs(actCnt);
        const size_t limit = std::min(actCnt, hsj::kMaxControlActions);
        for (size_t i = 0; i < limit; ++i) {
            if (prevPadActionDown[i]) {
                prevPadActionDown[i] = false;
                dispatch_game_action_event(defs[i].origVk, false);
            }
        }
    }

    void dispatch_game_action_event(uint16_t origVk, bool isDown) {
        if (origVk == VK_LBUTTON || origVk == VK_RBUTTON) {
            if (!isDown) return;
            hsj::ViewportRect vp{};
            int logW = hsj::kOriginalWidth;
            int logH = hsj::kOriginalHeight;
            presenter.active_geometry(vp, logW, logH);
            const hsj::Point2i eng = hsj::remap_mouse_to_engine(virtualClientX, virtualClientY, vp, logW, logH);
            inputDirty = true;
            if (inField) {
                fieldScene.on_mouse_click(eng.x, eng.y, origVk == VK_RBUTTON);
                if (fieldScene.return_to_title_requested()) return_to_title();
            } else {
                titleScene.on_mouse_click(eng.x, eng.y, origVk == VK_RBUTTON);
                if (titleScene.new_game_started()) enter_field("Save/NewGame.TSF");
                else if (!titleScene.selected_save_rel_path().empty()) enter_field(titleScene.selected_save_rel_path());
                else if (titleScene.quit_requested()) { running = false; PostQuitMessage(0); }
            }
            return;
        }
        inputDirty = true;
        if (inField) {
            if (isDown) {
                fieldScene.on_key_down(static_cast<int>(origVk));
                if (fieldScene.return_to_title_requested()) return_to_title();
            } else {
                fieldScene.on_key_up(static_cast<int>(origVk));
            }
        } else if (isDown) {
            titleScene.on_key_down(static_cast<int>(origVk));
            if (titleScene.new_game_started()) enter_field("Save/NewGame.TSF");
            else if (!titleScene.selected_save_rel_path().empty()) enter_field(titleScene.selected_save_rel_path());
            else if (titleScene.quit_requested()) { running = false; PostQuitMessage(0); }
        }
    }

    void poll_gamepad_pump() {
        if (cfg.headless) return;
        const uint64_t nowMs = GetTickCount64();
        const float dtSec = (lastPadPollMs == 0u || nowMs <= lastPadPollMs)
                                ? 0.016f
                                : static_cast<float>(nowMs - lastPadPollMs) / 1000.0f;
        lastPadPollMs = nowMs;
        const hsj::XInputPollOutput out = gamepad.poll(nowMs, dtSec, overlayMenu.is_open());

        const uint64_t prevGen = overlayMenu.generation();
        const bool statusChanged = overlayMenu.set_gamepad_status(out.connected, out.activeSlot);

        if (out.toggleMenuChord) {
            if (!overlayMenu.is_open()) overlayMenu.sync_from_config(cfg);
            overlayMenu.toggle_open();
            if (overlayMenu.is_open()) {
                release_active_pad_actions();
                if (inField) fieldScene.set_input_paused(true);
                update_client_cursor();
            } else {
                on_overlay_closed();
            }
            refresh_overlay_presenter();
            inputDirty = true;
            return;
        }

        if (overlayMenu.is_open()) {
            hsj::OverlayChangeFlags ch{};
            bool dirtyUi = statusChanged || (overlayMenu.generation() != prevGen);
            if (out.cursorDx != 0.0f || out.cursorDy != 0.0f) {
                int outW = 1920, outH = 1080;
                get_output_size(outW, outH);
                virtualClientX = std::clamp(virtualClientX + static_cast<int>(out.cursorDx), 0, std::max(0, outW - 1));
                virtualClientY = std::clamp(virtualClientY + static_cast<int>(out.cursorDy), 0, std::max(0, outH - 1));
                overlayMenu.on_mouse_move(virtualClientX, virtualClientY, ch);
                dirtyUi = true;
            }
            if (overlayMenu.is_capturing_pad() && out.firstCaptureButton != hsj::PadButton::None) {
                overlayMenu.on_pad_button_pressed(out.firstCaptureButton, ch);
                dirtyUi = true;
            } else {
                for (size_t i = 0; i < out.navCount; ++i) {
                    overlayMenu.on_pad_nav(out.navEvents[i], ch);
                    dirtyUi = true;
                }
            }
            if (ch.anyChanged) {
                sync_from_overlay(ch, false);
            } else if (!overlayMenu.is_open()) {
                on_overlay_closed();
                refresh_overlay_presenter();
                inputDirty = true;
            } else if (dirtyUi) {
                refresh_overlay_presenter();
                inputDirty = true;
            }
            release_active_pad_actions();
            return;
        }

        if (out.cursorDx != 0.0f || out.cursorDy != 0.0f) {
            int outW = 1920, outH = 1080;
            get_output_size(outW, outH);
            virtualClientX = std::clamp(virtualClientX + static_cast<int>(out.cursorDx), 0, std::max(0, outW - 1));
            virtualClientY = std::clamp(virtualClientY + static_cast<int>(out.cursorDy), 0, std::max(0, outH - 1));
            hsj::ViewportRect vp{};
            int logW = hsj::kOriginalWidth;
            int logH = hsj::kOriginalHeight;
            presenter.active_geometry(vp, logW, logH);
            const hsj::Point2i eng = hsj::remap_mouse_to_engine(virtualClientX, virtualClientY, vp, logW, logH);
            if (inField) fieldScene.on_mouse_move(eng.x, eng.y);
            else titleScene.on_mouse_move(eng.x, eng.y);
            inputDirty = true;
        }

        size_t actCnt = 0;
        const hsj::ActionDef* defs = hsj::get_action_defs(actCnt);
        const size_t limit = std::min(actCnt, cfg.controls.count);
        for (size_t i = 0; i < limit; ++i) {
            const auto& ab = cfg.controls.slots[i];
            const bool nowDown =
                (ab.pads[0] != hsj::PadButton::None && out.down[static_cast<size_t>(ab.pads[0])]) ||
                (ab.pads[1] != hsj::PadButton::None && out.down[static_cast<size_t>(ab.pads[1])]);
            const bool wasDown = prevPadActionDown[i];
            prevPadActionDown[i] = nowDown;
            if (nowDown != wasDown) {
                dispatch_game_action_event(defs[i].origVk, nowDown);
            }
        }
    }

    void get_output_size(int& outW, int& outH) const {
        if (!cfg.headless && hwnd) {
            RECT rc{};
            if (GetClientRect(hwnd, &rc) && (rc.right - rc.left) > 0 && (rc.bottom - rc.top) > 0) {
                outW = rc.right - rc.left;
                outH = rc.bottom - rc.top;
                return;
            }
        }
        outW = std::max(640, cfg.windowWidth);
        outH = std::max(400, cfg.windowHeight);
    }

    void refresh_overlay_presenter() {
        int outW = 1920, outH = 1080;
        get_output_size(outW, outH);
        presenter.update_overlay_menu(overlayMenu, outW, outH);
    }

    void update_window_title() {
        if (cfg.headless || !hwnd) return;
        const wchar_t* titleW = (hsj::lower_ascii(cfg.language) == "zh")
                                    ? L"\u5929\u5730\u52AB\u5916\u50B3\uFF1A\u5BF0\u795E\u7D50"
                                    : L"Tiandi Jie Gaiden: Huan Shen Jie";
        SetWindowTextW(hwnd, titleW);
    }

    void update_client_cursor() {
        if (cfg.headless || !hwnd) return;
        POINT pt{};
        RECT rc{};
        if (!GetCursorPos(&pt) || !ScreenToClient(hwnd, &pt) || !GetClientRect(hwnd, &rc) || !PtInRect(&rc, pt)) {
            return;
        }
        if (overlayMenu.is_open()) {
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
            return;
        }
        const bool hasCustom = inField ? fieldScene.has_cursor_sprite() : titleScene.has_cursor_sprite();
        SetCursor(hasCustom ? nullptr : LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
    }

    void flush_ini_save() {
        if (iniSavePending && !cfg.headless) {
            hsj::save_runtime_config_ini(iniPathW, cfg);
            iniSavePending = false;
        }
    }

    void on_overlay_closed() {
        if (hwnd && GetCapture() == hwnd) {
            ReleaseCapture();
        }
        flush_ini_save();
        if (inField) {
            fieldScene.set_input_paused(false);
        }
        update_client_cursor();
    }

    void sync_after_hotkey(bool persistIni = true) {
        overlayMenu.sync_from_config(cfg);
        refresh_overlay_presenter();
        inputDirty = true;
        if (persistIni && !cfg.headless) {
            hsj::save_runtime_config_ini(iniPathW, cfg);
            iniSavePending = false;
        }
    }

    void sync_from_overlay(const hsj::OverlayChangeFlags& ch, bool deferDiskSave = false) {
        if (!ch.anyChanged) return;
        overlayMenu.apply_to_config(cfg);
        if (ch.windowLayoutChanged && !cfg.headless && hwnd) {
            hsj::apply_window_mode(hwnd, cfg, savedPlacement, isBorderless, ch.windowSizeChanged);
        }
        if (ch.displayChanged) {
            presenter.set_vsync(cfg.vsync);
            presenter.set_target_present_hz(cfg.targetPresentHz);
            presenter.set_motion_interp(cfg.motionInterp);
            presenter.set_hd2d_enabled(cfg.hd2d);
            presenter.set_fmv_subtitles_enabled(cfg.fmvSubtitles);
        }
        if (ch.crtChanged) {
            presenter.set_crt_mode(cfg.crtMode);
            presenter.set_crt_params(
                cfg.scanlineStrength, cfg.maskStrength, cfg.bloomStrength,
                cfg.crtSharpness, cfg.crtCurvature, cfg.crtBrightness);
        }
        if (ch.sceneCfgChanged) {
            titleScene.set_widescreen(cfg.widescreen);
            titleScene.set_hd2d(cfg.hd2d);
            titleScene.set_vwf(cfg.vwf);
            titleScene.set_fmv_subtitles(cfg.fmvSubtitles);

            fieldScene.set_widescreen(cfg.widescreen);
            fieldScene.set_hd2d(cfg.hd2d);
            fieldScene.set_vwf(cfg.vwf);
            fieldScene.set_fmv_subtitles(cfg.fmvSubtitles);
        }
        if (ch.languageChanged) {
            update_window_title();
            if (inField) {
                fieldScene.set_language(cfg.language);
            } else {
                titleScene.set_language(cfg.language);
            }
        }
        refresh_overlay_presenter();
        inputDirty = true;
        if (!cfg.headless) {
            if (deferDiskSave) {
                iniSavePending = true;
            } else {
                hsj::save_runtime_config_ini(iniPathW, cfg);
                iniSavePending = false;
            }
        }
    }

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
        fieldScene.set_input_paused(overlayMenu.is_open());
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

        case WM_SETCURSOR:
            if (!st->cfg.headless && LOWORD(lParam) == HTCLIENT) {
                if (st->overlayMenu.is_open()) {
                    SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
                    return TRUE;
                }
                const bool hasCustom = st->inField ? st->fieldScene.has_cursor_sprite() : st->titleScene.has_cursor_sprite();
                if (hasCustom) {
                    SetCursor(nullptr);
                    return TRUE;
                }
            }
            break;

        case WM_KILLFOCUS:
            st->release_active_pad_actions();
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            st->overlayMenu.on_mouse_up(0, 0);
            if (st->overlayMenu.is_open()) {
                st->overlayMenu.set_open(false);
                st->on_overlay_closed();
                st->refresh_overlay_presenter();
                st->inputDirty = true;
            }
            st->flush_ini_save();
            if (st->inField) {
                st->fieldScene.clear_input_state();
            }
            return 0;

        case WM_KEYUP:
        case WM_SYSKEYUP:
            if (!st->overlayMenu.is_open()) {
                const hsj::WndProcRemapResult remap = hsj::resolve_wndproc_targets(st->cfg.controls, static_cast<uint16_t>(wParam));
                for (size_t i = 0; i < remap.extraCount; ++i) {
                    st->dispatch_game_action_event(remap.extraTargets[i], false);
                }
                if (remap.forwardOriginal && st->inField) {
                    st->fieldScene.on_key_up(static_cast<int>(wParam));
                }
            }
            return 0;

        case WM_SIZE:
            if (!st->cfg.headless && wParam != SIZE_MINIMIZED) {
                const int w = LOWORD(lParam);
                const int h = HIWORD(lParam);
                if (w > 0 && h > 0) {
                    st->presenter.resize(w, h);
                    st->presenter.update_overlay_menu(st->overlayMenu, w, h);
                }
            }
            return 0;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN: {
            const bool isSys = (msg == WM_SYSKEYDOWN);
            if (isSys && wParam == VK_F4 && !(st->overlayMenu.is_open() && st->overlayMenu.is_capturing())) {
                return DefWindowProcW(hwnd, msg, wParam, lParam);
            }
            const bool isRepeat = (lParam & (1 << 30)) != 0;
            const bool shiftHeld = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            if (st->overlayMenu.is_open() && st->overlayMenu.is_capturing()) {
                if (!isRepeat) {
                    hsj::OverlayChangeFlags ch{};
                    st->overlayMenu.on_key_down(wParam, shiftHeld, ch);
                    if (ch.anyChanged) st->sync_from_overlay(ch);
                    else { st->refresh_overlay_presenter(); st->inputDirty = true; }
                }
                return 0;
            }
            if (!isSys && (wParam == VK_F1 || wParam == VK_HOME)) {
                if (!isRepeat) {
                    st->overlayMenu.toggle_open();
                    if (st->overlayMenu.is_open()) {
                        st->release_active_pad_actions();
                        if (st->inField) {
                            st->fieldScene.set_input_paused(true);
                        }
                        st->update_client_cursor();
                    } else {
                        st->on_overlay_closed();
                    }
                    st->refresh_overlay_presenter();
                    st->inputDirty = true;
                }
                return 0;
            }
            if (!isSys && wParam == VK_F11) {
                if (!isRepeat) {
                    st->cfg.borderlessWindow = !st->cfg.borderlessWindow;
                    st->cfg.fullscreen = st->cfg.borderlessWindow;
                    hsj::apply_window_mode(hwnd, st->cfg, st->savedPlacement, st->isBorderless, false);
                    st->sync_after_hotkey(true);
                }
                return 0;
            }
            if (!isSys && wParam == VK_F9) {
                if (!isRepeat) {
                    st->cfg.crtMode = st->presenter.cycle_crt_mode();
                    st->sync_after_hotkey(true);
                }
                return 0;
            }
            if (!isSys && wParam == VK_F8) {
                if (!isRepeat) {
                    st->cfg.motionInterp = !st->cfg.motionInterp;
                    st->presenter.set_motion_interp(st->cfg.motionInterp);
                    hsj::RuntimeLogger::instance().logf(
                        "Hotkey F8: motion_interp=%d", st->cfg.motionInterp ? 1 : 0);
                    st->sync_after_hotkey(true);
                }
                return 0;
            }
            if (st->overlayMenu.is_open()) {
                hsj::OverlayChangeFlags ch{};
                st->overlayMenu.on_key_down(wParam, shiftHeld, ch);
                if (!st->overlayMenu.is_open()) {
                    st->on_overlay_closed();
                }
                if (ch.anyChanged) {
                    st->sync_from_overlay(ch);
                } else {
                    st->refresh_overlay_presenter();
                    st->inputDirty = true;
                }
                return 0;
            }
            st->inputDirty = true;
            const hsj::WndProcRemapResult remap = hsj::resolve_wndproc_targets(st->cfg.controls, static_cast<uint16_t>(wParam));
            for (size_t i = 0; i < remap.extraCount; ++i) {
                if (isRepeat && hsj::is_mouse_button_vk(remap.extraTargets[i])) continue;
                st->dispatch_game_action_event(remap.extraTargets[i], true);
            }
            if (remap.forwardOriginal) {
                st->dispatch_game_action_event(static_cast<uint16_t>(wParam), true);
            }
            return 0;
        }

        case WM_MOUSEWHEEL:
            if (st->overlayMenu.is_open()) {
                if (st->overlayMenu.on_mouse_wheel(GET_WHEEL_DELTA_WPARAM(wParam))) {
                    st->refresh_overlay_presenter();
                    st->inputDirty = true;
                }
                return 0;
            }
            break;

        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP: {
            const int cx = GET_X_LPARAM(lParam);
            const int cy = GET_Y_LPARAM(lParam);
            st->virtualClientX = cx;
            st->virtualClientY = cy;
            if (st->overlayMenu.is_open()) {
                const uint64_t prevGen = st->overlayMenu.generation();
                hsj::OverlayChangeFlags ch{};
                if (msg == WM_MOUSEMOVE) {
                    st->overlayMenu.on_mouse_move(cx, cy, ch);
                } else if (msg == WM_LBUTTONDOWN) {
                    if (!st->cfg.headless && !st->overlayMenu.is_capturing()) SetCapture(hwnd);
                    st->overlayMenu.on_mouse_down(cx, cy, false, ch);
                } else if (msg == WM_RBUTTONDOWN) {
                    st->overlayMenu.on_mouse_down(cx, cy, true, ch);
                } else if (msg == WM_MBUTTONDOWN) {
                    st->overlayMenu.on_mouse_button_bind(VK_MBUTTON, cx, cy, ch);
                } else if (msg == WM_XBUTTONDOWN) {
                    const WPARAM xvk = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2;
                    st->overlayMenu.on_mouse_button_bind(xvk, cx, cy, ch);
                } else if (msg == WM_LBUTTONUP) {
                    if (GetCapture() == hwnd) ReleaseCapture();
                    st->overlayMenu.on_mouse_up(cx, cy);
                    st->flush_ini_save();
                }
                if (!st->overlayMenu.is_open()) {
                    if (msg == WM_LBUTTONDOWN) st->swallowNextLButtonUp = true;
                    else if (msg == WM_RBUTTONDOWN) st->swallowNextRButtonUp = true;
                    st->on_overlay_closed();
                }
                if (ch.anyChanged) {
                    st->sync_from_overlay(ch, msg == WM_MOUSEMOVE && st->overlayMenu.is_dragging_slider());
                } else {
                    st->refresh_overlay_presenter();
                    if (msg != WM_MOUSEMOVE || st->overlayMenu.generation() != prevGen) {
                        st->inputDirty = true;
                    }
                }
                return 0;
            }
            if (msg == WM_LBUTTONUP) {
                if (GetCapture() == hwnd) ReleaseCapture();
                if (st->swallowNextLButtonUp) {
                    st->swallowNextLButtonUp = false;
                    return 0;
                }
                const hsj::WndProcRemapResult remap = hsj::resolve_wndproc_targets(st->cfg.controls, VK_LBUTTON);
                for (size_t i = 0; i < remap.extraCount; ++i) {
                    st->dispatch_game_action_event(remap.extraTargets[i], false);
                }
                return 0;
            }
            if (msg == WM_RBUTTONUP || msg == WM_MBUTTONUP || msg == WM_XBUTTONUP) {
                if (msg == WM_RBUTTONUP && st->swallowNextRButtonUp) {
                    st->swallowNextRButtonUp = false;
                    return 0;
                }
                const uint16_t upVk = (msg == WM_RBUTTONUP) ? VK_RBUTTON
                                    : (msg == WM_MBUTTONUP) ? VK_MBUTTON
                                    : ((GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2);
                const hsj::WndProcRemapResult remap = hsj::resolve_wndproc_targets(st->cfg.controls, upVk);
                for (size_t i = 0; i < remap.extraCount; ++i) {
                    st->dispatch_game_action_event(remap.extraTargets[i], false);
                }
                return 0;
            }
            hsj::ViewportRect vp{};
            int logW = hsj::kOriginalWidth;
            int logH = hsj::kOriginalHeight;
            st->presenter.active_geometry(vp, logW, logH);
            const hsj::Point2i eng = hsj::remap_mouse_to_engine(cx, cy, vp, logW, logH);
            st->inputDirty = true;
            if (msg == WM_MOUSEMOVE) {
                if (st->inField) st->fieldScene.on_mouse_move(eng.x, eng.y);
                else st->titleScene.on_mouse_move(eng.x, eng.y);
            } else {
                const uint16_t dnVk = (msg == WM_LBUTTONDOWN) ? VK_LBUTTON
                                    : (msg == WM_RBUTTONDOWN) ? VK_RBUTTON
                                    : (msg == WM_MBUTTONDOWN) ? VK_MBUTTON
                                    : ((GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? VK_XBUTTON1 : VK_XBUTTON2);
                const hsj::WndProcRemapResult remap = hsj::resolve_wndproc_targets(st->cfg.controls, dnVk);
                for (size_t i = 0; i < remap.extraCount; ++i) {
                    st->dispatch_game_action_event(remap.extraTargets[i], true);
                }
                if (remap.forwardOriginal && (dnVk == VK_LBUTTON || dnVk == VK_RBUTTON)) {
                    if (st->inField) {
                        st->fieldScene.on_mouse_click(eng.x, eng.y, dnVk == VK_RBUTTON);
                        if (st->fieldScene.return_to_title_requested()) {
                            st->return_to_title();
                        }
                    } else {
                        st->titleScene.on_mouse_click(eng.x, eng.y, dnVk == VK_RBUTTON);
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
    state.iniPathW = exeDirW + L"\\hsj_runtime.ini";
    state.cfg = hsj::load_runtime_config(state.iniPathW, cmdLineW ? cmdLineW : L"");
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
        hsj::RuntimeLogger::instance().install_crash_logger();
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
        POINT curPt{};
        GetCursorPos(&curPt);
        HMONITOR mon = MonitorFromPoint(curPt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(MONITORINFO);
        if (!GetMonitorInfoW(mon, &mi)) {
            mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
            mi.cbSize = sizeof(MONITORINFO);
            GetMonitorInfoW(mon, &mi);
        }

        DWORD dummyWinStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        const RECT winRect = hsj::compute_window_mode_rect(
            mi.rcMonitor, mi.rcWork, false, false,
            winW, winH, dummyWinStyle);

        const bool wantBorderless = state.cfg.borderlessWindow || state.cfg.fullscreen;
        if (wantBorderless) {
            state.cfg.borderlessWindow = true;
            state.cfg.fullscreen = true;
            style = WS_POPUP | WS_VISIBLE;
            exStyle &= ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_TOPMOST);
            const RECT bRect = hsj::compute_window_mode_rect(
                mi.rcMonitor, mi.rcWork, true, state.cfg.borderlessFitMonitor,
                winW, winH, style);
            winX = bRect.left;
            winY = bRect.top;
            winW = bRect.right - bRect.left;
            winH = bRect.bottom - bRect.top;
            state.isBorderless = true;
            state.savedPlacement.length = sizeof(WINDOWPLACEMENT);
            state.savedPlacement.showCmd = SW_SHOWNORMAL;
            state.savedPlacement.rcNormalPosition = winRect;
        } else {
            style = dummyWinStyle;
            winX = winRect.left;
            winY = winRect.top;
            winW = winRect.right - winRect.left;
            winH = winRect.bottom - winRect.top;
        }
    }

    const wchar_t* titleW = (hsj::lower_ascii(state.cfg.language) == "zh")
                                ? L"\u5929\u5730\u52AB\u5916\u50B3\uFF1A\u5BF0\u795E\u7D50"
                                : L"Tiandi Jie Gaiden: Huan Shen Jie";
    HWND hwnd = CreateWindowExW(
        exStyle, wc.lpszClassName, titleW, style,
        winX, winY, winW, winH, nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        return 1;
    }
    if (state.isBorderless && !state.cfg.headless) {
        SetWindowPos(hwnd, HWND_TOP, winX, winY, winW, winH, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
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

    state.overlayMenu.sync_from_config(state.cfg);
    if (state.cfg.qaOpenMenu >= 1 && state.cfg.qaOpenMenu <= 3) {
        state.overlayMenu.set_open(true, state.cfg.qaOpenMenu - 1);
    }
    state.fieldScene.set_external_input_poll(!state.cfg.headless);
    if (state.inField) {
        state.fieldScene.set_input_paused(state.overlayMenu.is_open());
    }
    state.refresh_overlay_presenter();

    hsj::RuntimeLogger::instance().logf(
        "HsjNative started: root='%s' lang=%s hd2d=%d ws=%d crt=%s motion_interp=%d hz=%d borderless=%d qa_open_menu=%d headless=%d qa_scene='%s' qa_map='%s' qa_eve_group=%d qa_movie='%s'",
        gameRootA.c_str(), state.cfg.language.c_str(), state.cfg.hd2d ? 1 : 0, state.cfg.widescreen ? 1 : 0,
        hsj::crt_mode_name(state.cfg.crtMode), state.cfg.motionInterp ? 1 : 0, state.cfg.targetPresentHz,
        (state.cfg.borderlessWindow || state.cfg.fullscreen) ? 1 : 0, state.cfg.qaOpenMenu,
        state.cfg.headless ? 1 : 0, state.cfg.qaScene.c_str(), state.cfg.qaMap.c_str(),
        state.cfg.qaEveGroup, state.cfg.qaMovie.c_str());

    // Submit initial frame immediately so headless QA dumps start on frame 0 without delay.
    hsj::TitleFrameOutput frameOut{};
    const float initAlpha = (state.cfg.headless && state.cfg.qaInterpAlpha >= 0.0f)
                                ? std::clamp(state.cfg.qaInterpAlpha, 0.0f, 1.0f)
                                : 1.0f;
    if (state.inField) state.fieldScene.render(frameOut, initAlpha);
    else state.titleScene.render(frameOut, initAlpha);
    if (frameOut.bgra8) {
        state.presenter.submit_frame_bgra8(
            frameOut.bgra8, frameOut.width, frameOut.height,
            frameOut.subtitleUtf8, frameOut.maskSubtitleBar, frameOut.hdQuads, true,
            frameOut.subPixelOffsetX, frameOut.subPixelOffsetY, frameOut.fgBgra8);
    }

    constexpr auto kLogicStep = std::chrono::milliseconds(40); // 25 Hz fixed logic tick
    auto prevTime = std::chrono::steady_clock::now();
    std::chrono::nanoseconds accum{0};
    if (!state.cfg.headless) {
        timeBeginPeriod(1);
    }

    MSG msg{};
    bool presentCadenceDue = false;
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

        state.poll_gamepad_pump();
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
            presentCadenceDue = true;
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

        const bool shouldRender = state.cfg.headless
            ? ticked
            : (ticked || state.inputDirty || presentCadenceDue);
        presentCadenceDue = false;
        if (shouldRender) {
            state.inputDirty = false;
            float alpha = 1.0f;
            if (state.cfg.headless) {
                if (state.cfg.qaInterpAlpha >= 0.0f) {
                    alpha = std::clamp(state.cfg.qaInterpAlpha, 0.0f, 1.0f);
                }
            } else if (state.cfg.motionInterp) {
                alpha = std::clamp(std::chrono::duration<float>(accum).count() / 0.040f, 0.0f, 1.0f);
            }
            frameOut = hsj::TitleFrameOutput{};
            if (state.inField) state.fieldScene.render(frameOut, alpha);
            else state.titleScene.render(frameOut, alpha);
            if (frameOut.bgra8) {
                state.presenter.submit_frame_bgra8(
                    frameOut.bgra8, frameOut.width, frameOut.height,
                    frameOut.subtitleUtf8, frameOut.maskSubtitleBar, frameOut.hdQuads, ticked,
                    frameOut.subPixelOffsetX, frameOut.subPixelOffsetY, frameOut.fgBgra8);
            }
        }

        if (state.cfg.headless) {
            Sleep(1);
        } else {
            // Single unified cadence: wake directly on D3D11Presenter's VBlank / high-res timer signal
            // (or immediately on Win32 input/window messages) with zero dual-loop beat stutter.
            HANDLE readyEv = state.presenter.present_ready_event();
            if (readyEv) {
                const DWORD waitRes = MsgWaitForMultipleObjects(1, &readyEv, FALSE, 25, QS_ALLINPUT);
                if (waitRes == WAIT_OBJECT_0 || waitRes == WAIT_TIMEOUT) {
                    presentCadenceDue = true;
                }
            } else {
                Sleep(1);
                presentCadenceDue = true;
            }
        }
    }

    if (!state.cfg.headless) {
        timeEndPeriod(1);
    }

    state.flush_ini_save();
    state.presenter.shutdown();
    state.fieldScene.shutdown();
    state.titleScene.shutdown();
    return 0;
}

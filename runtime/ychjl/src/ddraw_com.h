#pragma once

#include "config.h"

#include <ddraw.h>
#include <windows.h>

#include <cstdint>
#include <functional>

namespace ychjl {

using FrameSubmitCallback = std::function<void(
    const uint8_t* bgra8,
    const uint8_t* raw16,
    int raw16PitchBytes,
    int width,
    int height)>;
using CooperativeHwndCallback = std::function<void(HWND hwnd)>;

struct DirectDrawCallbacks {
    SurfacePixelFormat pixelFormat = SurfacePixelFormat::Rgb565;
    FrameSubmitCallback onPresentFrame;
    CooperativeHwndCallback onCooperativeHwnd;
};

// Creates a COM IDirectDraw proxy (supporting QueryInterface to IDirectDraw2 and IDirectDraw4,
// 640x480 16-bit RGB555/RGB565 surfaces, Flip/Blt/BltFast/Lock/Unlock/GetDC/ReleaseDC/Clipper/Palette).
HRESULT create_ddraw_proxy(const DirectDrawCallbacks& callbacks, void** outDirectDraw);

// Creates a COM IDirectDraw interface for DirectDrawCreateEx (supports IID_IDirectDraw / 2 / 4).
HRESULT create_ddraw_proxy_ex(const DirectDrawCallbacks& callbacks, REFIID iid, void** outDirectDraw);

// Helper filling DDPIXELFORMAT for RGB565 or RGB555 consistently across GetPixelFormat / GetSurfaceDesc / Lock.
void fill_ddpixelformat(SurfacePixelFormat fmt, DDPIXELFORMAT& outPf);

} // namespace ychjl

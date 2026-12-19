#pragma once

#include "../fmv_subtitles.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace hsj {

// Dynamic RAD Bink player wrapping binkw32.dll (640x480 for 1..11.dat, 640x400 for 12.dat)
// with frame-synced FmvSubtitles support and mandatory mute in --headless mode.
class BinkPlayer {
public:
    BinkPlayer() = default;
    ~BinkPlayer();

    BinkPlayer(const BinkPlayer&) = delete;
    BinkPlayer& operator=(const BinkPlayer&) = delete;

    bool init(const std::string& exeDirUtf8, bool headless);
    void shutdown();

    bool open(const std::string& movieDiskPathUtf8, const std::string& movieKey = "");
    void close();

    bool is_loaded() const { return m_dll != nullptr; }
    bool is_open() const { return m_hBink != nullptr; }
    int width() const { return m_width; }
    int height() const { return m_height; }
    uint32_t total_frames() const { return m_totalFrames; }
    uint32_t current_frame() const { return m_currentFrame; }
    bool is_finished() const;

    bool seek_to_frame(int targetFrame);
    bool decode_current_frame(std::vector<uint8_t>& outBgra8);
    bool advance_frame();
    bool bink_wait() const;

    bool active_subtitle(
        const FmvSubtitleCatalog* catalog,
        std::string& outText,
        bool& outMaskBottomBar) const;

private:
    using FnBinkOpenDirectSound = void*(WINAPI*)(DWORD);
    using FnBinkSetSoundSystem = int32_t(WINAPI*)(void*, uint32_t);
    using FnBinkOpen = void*(WINAPI*)(const char*, uint32_t);
    using FnBinkClose = void(WINAPI*)(void*);
    using FnBinkDoFrame = int32_t(WINAPI*)(void*);
    using FnBinkCopyToBuffer = int32_t(WINAPI*)(void*, void*, int32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    using FnBinkWait = int32_t(WINAPI*)(void*);
    using FnBinkNextFrame = void(WINAPI*)(void*);
    using FnBinkGoto = void(WINAPI*)(void*, uint32_t, int32_t);
    using FnBinkGetKeyFrame = uint32_t(WINAPI*)(void*, uint32_t, int32_t);
    using FnBinkSetSoundOnOff = int32_t(WINAPI*)(void*, int32_t);

    HMODULE m_dll = nullptr;
    bool m_headless = false;
    void* m_hBink = nullptr;
    std::string m_movieKey;
    int m_width = 0;
    int m_height = 0;
    uint32_t m_totalFrames = 0;
    uint32_t m_currentFrame = 0;

    FnBinkOpenDirectSound m_pOpenDS = nullptr;
    FnBinkSetSoundSystem m_pSetSoundSys = nullptr;
    FnBinkOpen m_pOpen = nullptr;
    FnBinkClose m_pClose = nullptr;
    FnBinkDoFrame m_pDoFrame = nullptr;
    FnBinkCopyToBuffer m_pCopyToBuf = nullptr;
    FnBinkWait m_pWait = nullptr;
    FnBinkNextFrame m_pNextFrame = nullptr;
    FnBinkGoto m_pGoto = nullptr;
    FnBinkGetKeyFrame m_pGetKeyFrame = nullptr;
    FnBinkSetSoundOnOff m_pSetSoundOnOff = nullptr;
};

} // namespace hsj

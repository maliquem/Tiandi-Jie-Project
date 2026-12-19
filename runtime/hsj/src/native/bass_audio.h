#pragma once

#include "vfs.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace hsj {

// Dynamic optional wrapper around Bass.dll (BASS 1.x API verified against hsj/ychjl).
// Runs in strict silent/no-op mode when --headless is enabled or Bass.dll is unavailable.
class BassAudio {
public:
    BassAudio() = default;
    ~BassAudio();

    BassAudio(const BassAudio&) = delete;
    BassAudio& operator=(const BassAudio&) = delete;

    bool init(const std::string& exeDirUtf8, HWND hwnd, bool headless);
    void shutdown();

    bool is_initialized() const { return m_initialized; }
    bool is_headless() const { return m_headless; }

    // Plays an MP3/WAV from VFS (Music.DAT or loose Multimedia/Music/...) in memory.
    bool play_bgm_from_vfs(const Vfs& vfs, const std::string& relOrDatEntry, bool loop = true);
    bool play_sfx_from_vfs(const Vfs& vfs, const std::string& relOrDatEntry);
    void stop_bgm();

private:
    using FnBassInit = BOOL(WINAPI*)(int, DWORD, DWORD, HWND);
    using FnBassFree = void(WINAPI*)(void);
    using FnBassSetVolume = BOOL(WINAPI*)(DWORD);
    using FnBassSetGlobalVolumes = BOOL(WINAPI*)(int, int, int);
    using FnBassStreamCreateFile = DWORD(WINAPI*)(BOOL, const void*, DWORD, DWORD, DWORD);
    using FnBassStreamPlay = BOOL(WINAPI*)(DWORD, BOOL, DWORD);
    using FnBassStreamFree = void(WINAPI*)(DWORD);
    using FnBassChannelStop = BOOL(WINAPI*)(DWORD);
    using FnBassSampleLoad = DWORD(WINAPI*)(BOOL, const void*, DWORD, DWORD, DWORD, DWORD);
    using FnBassSamplePlay = DWORD(WINAPI*)(DWORD);
    using FnBassSampleFree = void(WINAPI*)(DWORD);

    HMODULE m_dll = nullptr;
    bool m_headless = false;
    bool m_initialized = false;

    DWORD m_bgmStream = 0;
    std::vector<uint8_t> m_bgmBytes;
    DWORD m_sfxSample = 0;

    FnBassInit m_pInit = nullptr;
    FnBassFree m_pFree = nullptr;
    FnBassSetVolume m_pSetVolume = nullptr;
    FnBassSetGlobalVolumes m_pSetGlobalVol = nullptr;
    FnBassStreamCreateFile m_pStreamCreateFile = nullptr;
    FnBassStreamPlay m_pStreamPlay = nullptr;
    FnBassStreamFree m_pStreamFree = nullptr;
    FnBassChannelStop m_pChannelStop = nullptr;
    FnBassSampleLoad m_pSampleLoad = nullptr;
    FnBassSamplePlay m_pSamplePlay = nullptr;
    FnBassSampleFree m_pSampleFree = nullptr;
};

} // namespace hsj

#include "bass_audio.h"

#include "../runtime_util.h"

namespace hsj {
namespace {

constexpr DWORD kBassSampleLoop = 4u;

} // namespace

BassAudio::~BassAudio() {
    shutdown();
}

bool BassAudio::init(const std::string& exeDirUtf8, HWND hwnd, bool headless) {
    shutdown();
    m_headless = headless;
    if (m_headless) {
        // Strict silent mode: never initialize audio device or emit audible sound in --headless.
        m_initialized = true;
        return true;
    }

    m_dll = load_game_dll(exeDirUtf8, L"Bass.dll");
    if (!m_dll) return false;

    m_pInit = reinterpret_cast<FnBassInit>(GetProcAddress(m_dll, "BASS_Init"));
    m_pFree = reinterpret_cast<FnBassFree>(GetProcAddress(m_dll, "BASS_Free"));
    m_pSetVolume = reinterpret_cast<FnBassSetVolume>(GetProcAddress(m_dll, "BASS_SetVolume"));
    m_pSetGlobalVol = reinterpret_cast<FnBassSetGlobalVolumes>(GetProcAddress(m_dll, "BASS_SetGlobalVolumes"));
    m_pStreamCreateFile = reinterpret_cast<FnBassStreamCreateFile>(GetProcAddress(m_dll, "BASS_StreamCreateFile"));
    m_pStreamPlay = reinterpret_cast<FnBassStreamPlay>(GetProcAddress(m_dll, "BASS_StreamPlay"));
    m_pStreamFree = reinterpret_cast<FnBassStreamFree>(GetProcAddress(m_dll, "BASS_StreamFree"));
    m_pChannelStop = reinterpret_cast<FnBassChannelStop>(GetProcAddress(m_dll, "BASS_ChannelStop"));
    m_pSampleLoad = reinterpret_cast<FnBassSampleLoad>(GetProcAddress(m_dll, "BASS_SampleLoad"));
    m_pSamplePlay = reinterpret_cast<FnBassSamplePlay>(GetProcAddress(m_dll, "BASS_SamplePlay"));
    m_pSampleFree = reinterpret_cast<FnBassSampleFree>(GetProcAddress(m_dll, "BASS_SampleFree"));

    if (!m_pInit || !m_pFree) {
        shutdown();
        return false;
    }

    if (!m_pInit(-1, 44100u, 0u, hwnd)) {
        if (!m_pInit(0, 44100u, 0u, hwnd)) {
            shutdown();
            return false;
        }
    }
    m_initialized = true;
    return true;
}

void BassAudio::shutdown() {
    stop_bgm();
    if (m_sfxSample && m_pSampleFree) {
        m_pSampleFree(m_sfxSample);
    }
    m_sfxSample = 0;

    if (m_initialized && !m_headless && m_pFree) {
        m_pFree();
    }
    m_initialized = false;
    if (m_dll) {
        FreeLibrary(m_dll);
        m_dll = nullptr;
    }
    m_pInit = nullptr;
    m_pFree = nullptr;
    m_pSetVolume = nullptr;
    m_pSetGlobalVol = nullptr;
    m_pStreamCreateFile = nullptr;
    m_pStreamPlay = nullptr;
    m_pStreamFree = nullptr;
    m_pChannelStop = nullptr;
    m_pSampleLoad = nullptr;
    m_pSamplePlay = nullptr;
    m_pSampleFree = nullptr;
}

void BassAudio::stop_bgm() {
    if (m_bgmStream) {
        if (m_pChannelStop) m_pChannelStop(m_bgmStream);
        if (m_pStreamFree) m_pStreamFree(m_bgmStream);
        m_bgmStream = 0;
    }
    m_bgmBytes.clear();
}

bool BassAudio::play_bgm_from_vfs(const Vfs& vfs, const std::string& relOrDatEntry, bool loop) {
    if (!m_initialized || m_headless) return true;
    if (!m_pStreamCreateFile || !m_pStreamPlay) return false;

    stop_bgm();
    if (!vfs.read_file(relOrDatEntry, m_bgmBytes, "Music/Music.DAT")) {
        return false;
    }
    if (m_bgmBytes.empty()) return false;

    const DWORD flags = loop ? kBassSampleLoop : 0u;
    m_bgmStream = m_pStreamCreateFile(TRUE, m_bgmBytes.data(), 0u, static_cast<DWORD>(m_bgmBytes.size()), flags);
    if (!m_bgmStream) {
        m_bgmBytes.clear();
        return false;
    }
    return m_pStreamPlay(m_bgmStream, TRUE, flags) != FALSE;
}

bool BassAudio::play_sfx_from_vfs(const Vfs& vfs, const std::string& relOrDatEntry) {
    if (!m_initialized || m_headless) return true;
    if (!m_pSampleLoad || !m_pSamplePlay) return false;

    std::vector<uint8_t> wavBytes;
    if (!vfs.read_file(relOrDatEntry, wavBytes, "Music/Music.DAT") || wavBytes.empty()) {
        return false;
    }
    if (m_sfxSample && m_pSampleFree) {
        m_pSampleFree(m_sfxSample);
        m_sfxSample = 0;
    }
    m_sfxSample = m_pSampleLoad(TRUE, wavBytes.data(), 0u, static_cast<DWORD>(wavBytes.size()), 4u, 0u);
    if (!m_sfxSample) return false;
    return m_pSamplePlay(m_sfxSample) != 0u;
}

} // namespace hsj

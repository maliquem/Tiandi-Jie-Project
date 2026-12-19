#include "bink_player.h"

#include "../hooks.h"
#include "../runtime_util.h"

#include <algorithm>
#include <cstring>

namespace hsj {
namespace {

constexpr uint32_t kBinkSurface32 = 3u;       // BINKSURFACE32 (32-bit BGRX) verified in work/hsj/game/Exe/binkw32.dll (_BinkDDSurfaceType@4)
constexpr uint32_t kBinkCopyAll = 0x80000000u; // BINKCOPYALL: copy unchanged macroblocks too (essential after seek/fresh buffer)

struct BinkHeaderView {
    uint32_t width;
    uint32_t height;
    uint32_t frames;
    uint32_t frameNum;
};

} // namespace

BinkPlayer::~BinkPlayer() {
    shutdown();
}

bool BinkPlayer::init(const std::string& exeDirUtf8, bool headless) {
    shutdown();
    m_headless = headless;

    m_dll = load_game_dll(exeDirUtf8, L"binkw32.dll");
    if (!m_dll) return false;

    m_pOpenDS = reinterpret_cast<FnBinkOpenDirectSound>(GetProcAddress(m_dll, "_BinkOpenDirectSound@4"));
    m_pSetSoundSys = reinterpret_cast<FnBinkSetSoundSystem>(GetProcAddress(m_dll, "_BinkSetSoundSystem@8"));
    m_pOpen = reinterpret_cast<FnBinkOpen>(GetProcAddress(m_dll, "_BinkOpen@8"));
    m_pClose = reinterpret_cast<FnBinkClose>(GetProcAddress(m_dll, "_BinkClose@4"));
    m_pDoFrame = reinterpret_cast<FnBinkDoFrame>(GetProcAddress(m_dll, "_BinkDoFrame@4"));
    m_pCopyToBuf = reinterpret_cast<FnBinkCopyToBuffer>(GetProcAddress(m_dll, "_BinkCopyToBuffer@28"));
    m_pWait = reinterpret_cast<FnBinkWait>(GetProcAddress(m_dll, "_BinkWait@4"));
    m_pNextFrame = reinterpret_cast<FnBinkNextFrame>(GetProcAddress(m_dll, "_BinkNextFrame@4"));
    m_pGoto = reinterpret_cast<FnBinkGoto>(GetProcAddress(m_dll, "_BinkGoto@12"));
    m_pGetKeyFrame = reinterpret_cast<FnBinkGetKeyFrame>(GetProcAddress(m_dll, "_BinkGetKeyFrame@12"));
    m_pSetSoundOnOff = reinterpret_cast<FnBinkSetSoundOnOff>(GetProcAddress(m_dll, "_BinkSetSoundOnOff@8"));

    if (!m_pOpen || !m_pClose || !m_pDoFrame || !m_pCopyToBuf || !m_pNextFrame) {
        shutdown();
        return false;
    }

    if (!m_headless && m_pSetSoundSys && m_pOpenDS) {
        m_pSetSoundSys(reinterpret_cast<void*>(m_pOpenDS), 0u);
    }
    return true;
}

void BinkPlayer::shutdown() {
    close();
    if (m_dll) {
        FreeLibrary(m_dll);
        m_dll = nullptr;
    }
    m_pOpenDS = nullptr;
    m_pSetSoundSys = nullptr;
    m_pOpen = nullptr;
    m_pClose = nullptr;
    m_pDoFrame = nullptr;
    m_pCopyToBuf = nullptr;
    m_pWait = nullptr;
    m_pNextFrame = nullptr;
    m_pGoto = nullptr;
    m_pGetKeyFrame = nullptr;
    m_pSetSoundOnOff = nullptr;
}

bool BinkPlayer::open(const std::string& movieDiskPathUtf8, const std::string& movieKey) {
    close();
    if (!m_pOpen || movieDiskPathUtf8.empty()) return false;

    m_hBink = m_pOpen(movieDiskPathUtf8.c_str(), 0u);
    if (!m_hBink) return false;

    if (m_headless && m_pSetSoundOnOff) {
        m_pSetSoundOnOff(m_hBink, 0);
    }

    BinkHeaderView hdr{};
    std::memcpy(&hdr, m_hBink, sizeof(hdr));
    m_width = static_cast<int>(hdr.width);
    m_height = static_cast<int>(hdr.height);
    m_totalFrames = hdr.frames;
    m_currentFrame = std::max(1u, hdr.frameNum);
    m_movieKey = movieKey.empty() ? movieDiskPathUtf8 : movieKey;
    return m_width > 0 && m_height > 0 && m_totalFrames > 0u;
}

void BinkPlayer::close() {
    if (m_hBink && m_pClose) {
        m_pClose(m_hBink);
    }
    m_hBink = nullptr;
    m_movieKey.clear();
    m_width = 0;
    m_height = 0;
    m_totalFrames = 0;
    m_currentFrame = 0;
}

bool BinkPlayer::is_finished() const {
    return !m_hBink || (m_totalFrames > 0u && m_currentFrame >= m_totalFrames);
}

bool BinkPlayer::seek_to_frame(int targetFrame) {
    if (!m_hBink || !m_pDoFrame || !m_pCopyToBuf || !m_pNextFrame) return false;
    const uint32_t clamped = clamp_bink_seek_frame(targetFrame, m_totalFrames);
    if (clamped <= 1u) {
        if (m_currentFrame > 1u && m_pGoto) {
            m_pGoto(m_hBink, 1u, 1);
        }
        m_currentFrame = 1u;
        return true;
    }

    std::vector<uint8_t> scratch(static_cast<size_t>(m_width) * static_cast<size_t>(m_height) * 4u);
    const int32_t pitch = m_width * 4;
    uint32_t startFrame = 1u;
    if (m_pGoto && m_pGetKeyFrame) {
        const uint32_t kf = m_pGetKeyFrame(m_hBink, clamped, 0);
        if (kf > 1u && kf <= clamped) {
            m_pGoto(m_hBink, kf, 1);
            startFrame = kf;
        }
    }
    for (uint32_t f = startFrame; f < clamped; ++f) {
        m_pDoFrame(m_hBink);
        m_pCopyToBuf(m_hBink, scratch.data(), pitch, static_cast<uint32_t>(m_height), 0u, 0u, kBinkSurface32);
        m_pNextFrame(m_hBink);
    }
    BinkHeaderView hdr{};
    std::memcpy(&hdr, m_hBink, sizeof(hdr));
    m_currentFrame = std::max(1u, hdr.frameNum);
    return true;
}

bool BinkPlayer::decode_current_frame(std::vector<uint8_t>& outBgra8) {
    if (!m_hBink || !m_pDoFrame || !m_pCopyToBuf || m_width <= 0 || m_height <= 0) return false;
    outBgra8.resize(static_cast<size_t>(m_width) * static_cast<size_t>(m_height) * 4u);
    m_pDoFrame(m_hBink);
    m_pCopyToBuf(
        m_hBink,
        outBgra8.data(),
        m_width * 4,
        static_cast<uint32_t>(m_height),
        0u,
        0u,
        kBinkSurface32 | kBinkCopyAll);

    // Force opaque alpha channel (Bink BINKSURFACE32 leaves top byte zeroed).
    for (size_t i = 3u; i < outBgra8.size(); i += 4u) {
        outBgra8[i] = 255u;
    }

    BinkHeaderView hdr{};
    std::memcpy(&hdr, m_hBink, sizeof(hdr));
    if (hdr.frameNum > 0u) {
        m_currentFrame = hdr.frameNum;
    }
    return true;
}

bool BinkPlayer::advance_frame() {
    if (!m_hBink || !m_pNextFrame) return false;
    if (m_currentFrame >= m_totalFrames) return false;
    m_pNextFrame(m_hBink);
    BinkHeaderView hdr{};
    std::memcpy(&hdr, m_hBink, sizeof(hdr));
    m_currentFrame = std::max(m_currentFrame + 1u, hdr.frameNum);
    return true;
}

bool BinkPlayer::bink_wait() const {
    if (!m_hBink || !m_pWait) return false;
    return m_pWait(m_hBink) != 0;
}

bool BinkPlayer::active_subtitle(
    const FmvSubtitleCatalog* catalog,
    std::string& outText,
    bool& outMaskBottomBar) const {
    outText.clear();
    outMaskBottomBar = false;
    if (!catalog || !m_hBink || m_currentFrame == 0u) return false;
    return lookup_fmv_subtitle(*catalog, m_movieKey, static_cast<int>(m_currentFrame), outText, outMaskBottomBar);
}

} // namespace hsj

#include "sf2_sprite.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <algorithm>
#include <cstring>

namespace hsj {

bool Sf2Sprite::load_from_bytes(
    const std::vector<uint8_t>& rawSf2,
    const std::string& containerName,
    const std::string& entryPath,
    SurfacePixelFormat fmt,
    const BucketBManifest* hdManifest,
    const std::string& gameRootDir) {
    m_uncompressed.clear();
    m_anims.clear();
    m_frames.clear();
    m_animCount = 0;
    m_frameCount = 0;
    m_canvasW = 0;
    m_canvasH = 0;
    m_frameTableOff = 0;
    m_hdAssetId = UINT32_MAX;
    m_bucketBEligible = false;

    if (!decompress_sf2_to_uncompressed(rawSf2.data(), rawSf2.size(), m_uncompressed)) {
        return false;
    }
    if (m_uncompressed.size() < kSf2HeaderSize) return false;

    uint32_t cw = 0, ch = 0, animOff = 0, animSz = 0, frmOff = 0;
    uint16_t nAnim = 0, nFrm = 0;
    std::memcpy(&cw, m_uncompressed.data() + 0x0Cu, 4u);
    std::memcpy(&ch, m_uncompressed.data() + 0x10u, 4u);
    std::memcpy(&nAnim, m_uncompressed.data() + 0x14u, 2u);
    std::memcpy(&animOff, m_uncompressed.data() + 0x16u, 4u);
    std::memcpy(&animSz, m_uncompressed.data() + 0x1Au, 4u);
    std::memcpy(&nFrm, m_uncompressed.data() + 0x1Eu, 2u);
    std::memcpy(&frmOff, m_uncompressed.data() + 0x20u, 4u);
    if (nFrm == 0u || !range_within(frmOff, static_cast<uint64_t>(nFrm) * 4ull, m_uncompressed.size())) {
        return false;
    }

    m_containerName = containerName;
    m_entryPath = entryPath;
    m_gameRootDir = gameRootDir;
    m_fmt = fmt;
    m_hdManifest = hdManifest;
    m_canvasW = static_cast<int>(cw);
    m_canvasH = static_cast<int>(ch);
    m_animCount = nAnim;
    m_frameCount = nFrm;
    m_frameTableOff = frmOff;

    if (nAnim > 0u && range_within(animOff, static_cast<uint64_t>(nAnim) * 4ull, m_uncompressed.size()) &&
        range_within(animOff, animSz, m_uncompressed.size())) {
        const size_t animEnd = static_cast<size_t>(animOff) + static_cast<size_t>(animSz);
        m_anims.resize(nAnim);
        for (uint16_t ai = 0; ai < nAnim; ++ai) {
            uint32_t ao = 0;
            std::memcpy(&ao, m_uncompressed.data() + animOff + static_cast<size_t>(ai) * 4u, 4u);
            uint32_t nextAo = static_cast<uint32_t>(animEnd);
            if (ai + 1u < nAnim) {
                std::memcpy(&nextAo, m_uncompressed.data() + animOff + static_cast<size_t>(ai + 1u) * 4u, 4u);
            }
            if (ao < animOff || nextAo < ao || nextAo > animEnd || nextAo - ao < 0x5Eu) continue;
            const uint8_t* rec = m_uncompressed.data() + ao;
            Sf2AnimRecord ar{};
            std::memcpy(&ar.bboxX, rec + 0x00u, 4u);
            std::memcpy(&ar.bboxY, rec + 0x04u, 4u);
            std::memcpy(&ar.bboxW, rec + 0x08u, 4u);
            std::memcpy(&ar.bboxH, rec + 0x0Cu, 4u);
            uint16_t subCnt = 0;
            std::memcpy(&subCnt, rec + 0x54u, 2u);
            const size_t recLen = static_cast<size_t>(nextAo - ao);
            for (uint16_t s = 0; s < subCnt; ++s) {
                const size_t so = 0x5Eu + static_cast<size_t>(s) * 29u;
                if (so + 6u > recLen) break;
                Sf2AnimSubframe sf{};
                std::memcpy(&sf.frameIdx, rec + so + 0u, 2u);
                std::memcpy(&sf.dx, rec + so + 2u, 2u);
                std::memcpy(&sf.dy, rec + so + 4u, 2u);
                if (so + 14u <= recLen) {
                    sf.blendMode = rec[so + 10u];
                    sf.blendAlpha = rec[so + 11u];
                }
                ar.subframes.push_back(sf);
            }
            m_anims[ai] = std::move(ar);
        }
    }

    // Enforce strict Bucket-C exclusion (0% pixel art/sprites/tiles/UI chrome ever upscaled).
    if (hdManifest && !gameRootDir.empty() && !is_forbidden_bucket_c_asset(containerName, entryPath)) {
        Sf2Fingerprint fp{};
        if (compute_sf2_fingerprint(m_uncompressed.data(), m_uncompressed.size(), false, fp)) {
            const auto it = hdManifest->sf2ByFp.find(fp);
            if (it != hdManifest->sf2ByFp.end()) {
                m_hdAssetId = it->second;
                m_bucketBEligible = true;
            }
        }
    }
    return true;
}

bool Sf2Sprite::load_from_vfs(
    const Vfs& vfs,
    const std::string& relPath,
    const std::string& fallbackDatRel,
    SurfacePixelFormat fmt,
    const BucketBManifest* hdManifest) {
    std::vector<uint8_t> raw;
    std::string origin;
    if (!vfs.read_file(relPath, raw, fallbackDatRel, &origin)) {
        return false;
    }
    const bool fromDat = origin.size() >= 4u &&
                         lower_ascii(origin.substr(origin.size() - 4u)) == ".dat";
    const std::string container = fromDat ? origin : std::string("<loose>");
    const size_t sep = relPath.find("::");
    const std::string cleanEntry = (sep == std::string::npos) ? relPath : relPath.substr(sep + 2u);
    return load_from_bytes(raw, container, cleanEntry, fmt, hdManifest, vfs.game_root());
}

const Sf2DecodedFrame* Sf2Sprite::get_frame(uint32_t frameIdx) {
    if (frameIdx >= m_frameCount || m_uncompressed.empty()) return nullptr;
    auto it = m_frames.find(frameIdx);
    if (it != m_frames.end()) {
        return &it->second;
    }

    uint32_t fOff = 0;
    std::memcpy(&fOff, m_uncompressed.data() + m_frameTableOff + static_cast<size_t>(frameIdx) * 4u, 4u);
    if (!range_within(fOff, 24ull, m_uncompressed.size())) return nullptr;

    int32_t pw = 0, ph = 0, refId = 0;
    std::memcpy(&pw, m_uncompressed.data() + fOff + 4u, 4u);
    std::memcpy(&ph, m_uncompressed.data() + fOff + 8u, 4u);
    std::memcpy(&refId, m_uncompressed.data() + fOff + 12u, 4u);

    Sf2DecodedFrame dec{};
    std::vector<uint8_t> dummyRgba;
    // SF2 tiles are stored in RGB555; decode natively as RGB555 and convert to RGB565 if requested.
    if (!decode_sf2_frame_1x(
            m_uncompressed.data(), m_uncompressed.size(), frameIdx, false,
            dec.gridW, dec.gridH, dec.rgb16, dec.opaque, dummyRgba)) {
        return nullptr;
    }
    dec.pixelW = (pw > 0) ? std::min<int>(pw, dec.gridW) : dec.gridW;
    dec.pixelH = (ph > 0) ? std::min<int>(ph, dec.gridH) : dec.gridH;
    dec.refId = refId;

    if (m_fmt == SurfacePixelFormat::Rgb565) {
        for (size_t i = 0; i < dec.rgb16.size(); ++i) {
            if (dec.opaque[i]) {
                dec.rgb16[i] = rgb555_to_rgb565(dec.rgb16[i]);
            }
        }
    }

    if (m_bucketBEligible && m_hdManifest && m_hdAssetId != UINT32_MAX) {
        dec.hdPic = load_sf2_hd_picture(
            *m_hdManifest,
            m_gameRootDir,
            m_hdAssetId,
            frameIdx,
            m_uncompressed.data(),
            m_uncompressed.size(),
            m_fmt);
    }

    auto [ins, _] = m_frames.emplace(frameIdx, std::move(dec));
    return &ins->second;
}

const Sf2AnimRecord* Sf2Sprite::get_anim(uint32_t animIdx) const {
    if (animIdx >= m_anims.size()) return nullptr;
    return &m_anims[animIdx];
}

bool Sf2Sprite::blit_to_fb(
    uint32_t frameIdx,
    int dstX,
    int dstY,
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    int fade32,
    bool hdEnabled,
    std::vector<HdQuadDraw>* outHdQuads,
    bool flipX,
    uint8_t blendMode,
    uint8_t blendAlpha) {
    if (!fb16 || fbW <= 0 || fbH <= 0) return false;
    const Sf2DecodedFrame* f = get_frame(frameIdx);
    if (!f) return false;
    if (fade32 <= 0) return true;

    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);
    const int drawW = f->pixelW;
    const int drawH = f->pixelH;
    const int alpha16 = std::clamp<int>(blendAlpha > 0 ? blendAlpha : 16, 1, 16);
    for (int y = 0; y < drawH; ++y) {
        const int ty = dstY + y;
        if (ty < 0 || ty >= fbH) continue;
        const size_t srcRow = static_cast<size_t>(y) * static_cast<size_t>(f->gridW);
        const size_t dstRow = static_cast<size_t>(ty) * static_cast<size_t>(fbW);
        for (int x = 0; x < drawW; ++x) {
            const int tx = dstX + x;
            if (tx < 0 || tx >= fbW) continue;
            const int sx = flipX ? (drawW - 1 - x) : x;
            const size_t si = srcRow + static_cast<size_t>(sx);
            if (!f->opaque[si]) continue;
            const uint16_t rawPx = f->rgb16[si];
            const uint16_t srcPx = (fade32 >= 32) ? rawPx : scale_rgb16(rawPx, is565, fade32);
            if (blendMode == 0u) {
                fb16[dstRow + static_cast<size_t>(tx)] = srcPx;
                continue;
            }
            const uint16_t dstPx = fb16[dstRow + static_cast<size_t>(tx)];
            const int gMax = is565 ? 63 : 31;
            const int gShift = is565 ? 5 : 5;
            const int rShift = is565 ? 11 : 10;
            const int sr = (srcPx >> rShift) & 0x1F;
            const int sg = (srcPx >> gShift) & gMax;
            const int sb = srcPx & 0x1F;
            const int dr = (dstPx >> rShift) & 0x1F;
            const int dg = (dstPx >> gShift) & gMax;
            const int db = dstPx & 0x1F;
            int rr = dr, rg = dg, rb = db;
            if (blendMode == 2u) {
                rr = std::min(31, dr + (sr * alpha16) / 16);
                rg = std::min(gMax, dg + (sg * alpha16) / 16);
                rb = std::min(31, db + (sb * alpha16) / 16);
            } else {
                const int inv = 16 - alpha16;
                rr = (dr * inv + sr * alpha16) / 16;
                rg = (dg * inv + sg * alpha16) / 16;
                rb = (db * inv + sb * alpha16) / 16;
            }
            fb16[dstRow + static_cast<size_t>(tx)] = static_cast<uint16_t>((rr << rShift) | (rg << gShift) | rb);
        }
    }

    if (hdEnabled && outHdQuads && f->hdPic) {
        HdQuadDraw q{};
        q.pic = f->hdPic;
        q.dstX = dstX;
        q.dstY = dstY;
        q.srcX = flipX ? (f->hdPic->width1x - drawW) : 0;
        q.srcY = 0;
        q.clipW = drawW;
        q.clipH = drawH;
        q.fadeScale = static_cast<float>(std::clamp(fade32, 0, 32)) / 32.0f;
        q.exactOnly = (fade32 >= 32);
        q.flipX = flipX;
        outHdQuads->push_back(std::move(q));
    }
    return true;
}

bool Sf2Sprite::blit_anim(
    uint32_t animIdx,
    int offsetX,
    int offsetY,
    uint16_t* fb16,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    int fade32,
    bool hdEnabled,
    std::vector<HdQuadDraw>* outHdQuads,
    bool flipX) {
    const Sf2AnimRecord* ar = get_anim(animIdx);
    if (!ar || ar->subframes.empty()) return false;
    bool drew = false;
    for (const auto& sf : ar->subframes) {
        if (blit_to_fb(
                sf.frameIdx,
                offsetX + sf.dx,
                offsetY + sf.dy,
                fb16, fbW, fbH, fmt, fade32, hdEnabled, outHdQuads, flipX,
                sf.blendMode, sf.blendAlpha)) {
            drew = true;
        }
    }
    return drew;
}

} // namespace hsj

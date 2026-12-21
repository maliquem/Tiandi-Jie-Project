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
            uint16_t dur = 0;
            std::memcpy(&dur, rec + 0x22u, 2u);
            ar.durationTicks = (dur > 0u) ? dur : 1u;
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
                if (so + 13u <= recLen) {
                    sf.blendMode = rec[so + 10u];
                    int16_t alphaWord = 0;
                    std::memcpy(&alphaWord, rec + so + 11u, 2u);
                    sf.blendAlpha = static_cast<uint8_t>(std::clamp<int>(alphaWord, 0, 16));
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
    const bool isShadowAlpha = (blendMode == 1u);
    const bool isAdditive = (blendMode == 2u);
    const int alpha16 = (blendAlpha > 0u) ? std::clamp<int>(blendAlpha, 1, 16) : (isShadowAlpha ? 8 : 16);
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
            if (!isShadowAlpha && !isAdditive) {
                fb16[dstRow + static_cast<size_t>(tx)] = srcPx;
                continue;
            }
            const uint16_t dstPx = fb16[dstRow + static_cast<size_t>(tx)];
            const int gMax = is565 ? 63 : 31;
            const int gShift = 5;
            const int rShift = is565 ? 11 : 10;
            const int sr = (srcPx >> rShift) & 0x1F;
            const int sg = (srcPx >> gShift) & gMax;
            const int sb = srcPx & 0x1F;
            const int dr = (dstPx >> rShift) & 0x1F;
            const int dg = (dstPx >> gShift) & gMax;
            const int db = dstPx & 0x1F;
            int rr = dr, rg = dg, rb = db;
            if (isAdditive) {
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

bool Sf2Sprite::rasterize_opaque_mask(
    int dstW,
    int dstH,
    std::vector<uint8_t>& outMask,
    bool markOutsideBlocked) const {
    outMask.clear();
    if (dstW <= 0 || dstH <= 0 || m_frameCount == 0u || m_uncompressed.size() < kSf2HeaderSize) {
        return false;
    }
    const size_t maxBytes = m_uncompressed.size();
    uint16_t tileW = 0, tileH = 0, tileCnt = 0;
    uint32_t tileTblOff = 0;
    std::memcpy(&tileW, m_uncompressed.data() + 0x07u, 2u);
    std::memcpy(&tileH, m_uncompressed.data() + 0x09u, 2u);
    std::memcpy(&tileCnt, m_uncompressed.data() + 0x28u, 2u);
    std::memcpy(&tileTblOff, m_uncompressed.data() + 0x2Au, 4u);
    if (tileW == 0u || tileH == 0u ||
        !range_within(m_frameTableOff, static_cast<uint64_t>(m_frameCount) * 4ull, maxBytes) ||
        !range_within(tileTblOff, static_cast<uint64_t>(tileCnt) * 4ull, maxBytes)) {
        return false;
    }

    struct Placement {
        uint32_t frameIdx;
        int ox;
        int oy;
    };
    std::vector<Placement> placements;
    for (const auto& ar : m_anims) {
        for (const auto& sf : ar.subframes) {
            if (sf.frameIdx < m_frameCount) {
                placements.push_back(Placement{sf.frameIdx, sf.dx, sf.dy});
            }
        }
    }
    if (placements.empty()) {
        placements.push_back(Placement{0u, 0, 0});
    }

    outMask.assign(static_cast<size_t>(dstW) * static_cast<size_t>(dstH), markOutsideBlocked ? 1u : 0u);

    auto read_frame_header = [&](uint32_t frameIdx, uint32_t& outOff, uint16_t& cols, uint16_t& rows, int& pw, int& ph) -> bool {
        if (frameIdx >= m_frameCount) return false;
        std::memcpy(&outOff, m_uncompressed.data() + m_frameTableOff + static_cast<size_t>(frameIdx) * 4u, 4u);
        if (!range_within(outOff, 24ull, maxBytes)) return false;
        std::memcpy(&cols, m_uncompressed.data() + outOff, 2u);
        std::memcpy(&rows, m_uncompressed.data() + outOff + 2u, 2u);
        int32_t rawPw = 0, rawPh = 0;
        std::memcpy(&rawPw, m_uncompressed.data() + outOff + 4u, 4u);
        std::memcpy(&rawPh, m_uncompressed.data() + outOff + 8u, 4u);
        const uint64_t nCells = static_cast<uint64_t>(cols) * static_cast<uint64_t>(rows);
        if (cols == 0u || rows == 0u || !range_within(static_cast<uint64_t>(outOff) + 24ull, nCells * 2ull, maxBytes)) {
            return false;
        }
        const uint64_t gw64 = static_cast<uint64_t>(cols) * static_cast<uint64_t>(tileW);
        const uint64_t gh64 = static_cast<uint64_t>(rows) * static_cast<uint64_t>(tileH);
        if (gw64 == 0ull || gh64 == 0ull || gw64 > 8192ull || gh64 > 8192ull) {
            return false;
        }
        const int gw = static_cast<int>(gw64);
        const int gh = static_cast<int>(gh64);
        pw = (rawPw > 0) ? std::min(rawPw, gw) : gw;
        ph = (rawPh > 0) ? std::min(rawPh, gh) : gh;
        return pw > 0 && ph > 0;
    };

    // Pass 1: clear MB coverage rects before stamping walls so overlapping subframes never erase walls.
    if (markOutsideBlocked) {
        for (const auto& pl : placements) {
            uint32_t fOff = 0;
            uint16_t cols = 0, rows = 0;
            int pw = 0, ph = 0;
            if (!read_frame_header(pl.frameIdx, fOff, cols, rows, pw, ph)) continue;
            const int x0 = std::max(0, pl.ox);
            const int y0 = std::max(0, pl.oy);
            const int x1 = std::min(dstW, pl.ox + pw);
            const int y1 = std::min(dstH, pl.oy + ph);
            if (x0 >= x1 || y0 >= y1) continue;
            const size_t span = static_cast<size_t>(x1 - x0);
            for (int y = y0; y < y1; ++y) {
                std::memset(outMask.data() + static_cast<size_t>(y) * static_cast<size_t>(dstW) + static_cast<size_t>(x0), 0, span);
            }
        }
    }

    // Pass 2: stamp opaque RLE pixels across every placement directly into outMask.
    bool stampedAny = false;
    for (const auto& pl : placements) {
        uint32_t fOff = 0;
        uint16_t cols = 0, rows = 0;
        int pw = 0, ph = 0;
        if (!read_frame_header(pl.frameIdx, fOff, cols, rows, pw, ph)) continue;
        stampedAny = true;

        for (uint16_t r = 0; r < rows; ++r) {
            const int rowBaseY = pl.oy + static_cast<int>(r) * static_cast<int>(tileH);
            if (rowBaseY >= dstH || rowBaseY + static_cast<int>(tileH) <= 0) continue;
            for (uint16_t c = 0; c < cols; ++c) {
                const int colBaseX = pl.ox + static_cast<int>(c) * static_cast<int>(tileW);
                if (colBaseX >= dstW || colBaseX + static_cast<int>(tileW) <= 0) continue;
                int16_t tidx = -1;
                std::memcpy(&tidx, m_uncompressed.data() + fOff + 24u + (static_cast<size_t>(r) * cols + c) * 2u, 2u);
                if (tidx < 0 || static_cast<uint16_t>(tidx) >= tileCnt) continue;

                uint32_t tileOff = 0;
                std::memcpy(&tileOff, m_uncompressed.data() + tileTblOff + static_cast<size_t>(tidx) * 4u, 4u);
                size_t pos = tileOff;
                if (pos >= maxBytes) continue;

                for (uint16_t ty = 0; ty < tileH; ++ty) {
                    const int ly = static_cast<int>(r) * static_cast<int>(tileH) + static_cast<int>(ty);
                    const int my = pl.oy + ly;
                    uint16_t tx = 0;
                    while (tx < tileW && pos < maxBytes) {
                        const uint8_t ctrl = m_uncompressed[pos++];
                        const uint16_t cnt = static_cast<uint16_t>((ctrl & 0x3Fu) + 1u);
                        if (tx + cnt > tileW) break;
                        const uint8_t tag = static_cast<uint8_t>(ctrl >> 6);
                        if (tag == 1u) {
                            // transparent skip
                        } else {
                            const uint64_t adv = (tag == 3u) ? 2ull : static_cast<uint64_t>(cnt) * 2ull;
                            if (!range_within(pos, adv, maxBytes)) break;
                            pos += static_cast<size_t>(adv);
                            if (ly < ph && my >= 0 && my < dstH) {
                                uint8_t* dstRow = outMask.data() + static_cast<size_t>(my) * static_cast<size_t>(dstW);
                                const int lx0 = static_cast<int>(c) * static_cast<int>(tileW) + static_cast<int>(tx);
                                const int xStart = std::max(0, pl.ox + lx0);
                                const int xEnd = std::min({dstW, pl.ox + pw, pl.ox + lx0 + static_cast<int>(cnt)});
                                for (int mx = xStart; mx < xEnd; ++mx) {
                                    dstRow[mx] = 1u;
                                }
                            }
                        }
                        tx = static_cast<uint16_t>(tx + cnt);
                    }
                }
            }
        }
    }
    return stampedAny;
}

} // namespace hsj

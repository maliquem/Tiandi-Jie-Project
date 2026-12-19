#include "hd_texture_pack.h"

#include "pixel_math.h"
#include "runtime_util.h"

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>

namespace hsj {
namespace {

// All 17 strictly forbidden Bucket-C combat/FX/floor DATs (0% upscale ever, matches tools/hsj/classify_assets.py).
constexpr const char* kForbiddenBucketCDats[] = {
    "attdir.dat", "bakdir.dat", "defdir.dat", "effdir.dat", "enddir.dat",
    "flrdir.dat", "hitdir.dat", "lupdir.dat", "magdir.dat", "misdir.dat",
    "movdir.dat", "recdir.dat", "reddir.dat", "shodir.dat", "stndir.dat",
    "usedir.dat", "wekdir.dat",
};

inline uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    static constexpr std::array<uint32_t, 256> kTable = make_crc32_table();
    for (size_t i = 0; i < len; ++i) {
        crc = kTable[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

inline uint8_t expand5_to_8(uint16_t c5) {
    return static_cast<uint8_t>((c5 << 3) | (c5 >> 2));
}

inline uint8_t expand6_to_8(uint16_t c6) {
    return static_cast<uint8_t>((c6 << 2) | (c6 >> 4));
}

inline uint16_t rgb565_to_canonical_rgb555(uint16_t px565) {
    return static_cast<uint16_t>(((px565 >> 1) & 0x7FE0u) | (px565 & 0x001Fu));
}

inline void expand_px16_to_rgba(uint16_t px, bool isRgb565, uint8_t& r, uint8_t& g, uint8_t& b) {
    if (isRgb565) {
        r = expand5_to_8(static_cast<uint16_t>((px >> 11) & 0x1Fu));
        g = expand6_to_8(static_cast<uint16_t>((px >> 5) & 0x3Fu));
        b = expand5_to_8(static_cast<uint16_t>(px & 0x1Fu));
    } else {
        r = expand5_to_8(static_cast<uint16_t>((px >> 10) & 0x1Fu));
        g = expand5_to_8(static_cast<uint16_t>((px >> 5) & 0x1Fu));
        b = expand5_to_8(static_cast<uint16_t>(px & 0x1Fu));
    }
}

std::string basename_lower(const std::string& path) {
    const size_t slash = path.find_last_of("\\/");
    return lower_ascii((slash == std::string::npos) ? path : path.substr(slash + 1u));
}

std::string stem_lower(const std::string& path) {
    std::string base = basename_lower(path);
    const size_t dot = base.find_last_of('.');
    return (dot == std::string::npos) ? base : base.substr(0u, dot);
}

std::string parent_dir_name_lower(const std::string& path) {
    const size_t slash = path.find_last_of("\\/");
    if (slash == std::string::npos || slash == 0u) return {};
    const size_t prev = path.find_last_of("\\/", slash - 1u);
    const size_t start = (prev == std::string::npos) ? 0u : (prev + 1u);
    return lower_ascii(path.substr(start, slash - start));
}

bool is_portrait_bust_stem(const std::string& stemLow) {
    // Matches `^\d+-2$` (dialogue character busts inside Sys.DAT)
    const size_t dash = stemLow.find('-');
    if (dash == std::string::npos || dash == 0u || dash + 2u != stemLow.size()) return false;
    if (stemLow[dash + 1u] != '2') return false;
    for (size_t i = 0; i < dash; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(stemLow[i]))) return false;
    }
    return true;
}

bool is_allowed_menu_2d_stem(const std::string& stemLow) {
    // Exact 12 audited 2D illustrated stems in menusdir.DAT / Multimedia/menus/ (matches tools/hsj/classify_assets.py).
    static constexpr const char* kAllowedMenuStems[] = {
        "men_0001", "men_0002", "men_9003", "men_9300", "men_9304", "men9001",
        "men4010", "men4011", "men4012", "men4013", "men4014", "men4015",
    };
    for (const char* allowed : kAllowedMenuStems) {
        if (stemLow == allowed) return true;
    }
    return false;
}

bool parse_hex_thumb_rgb(const std::string& hex, std::array<uint8_t, 48>& outRgb) {
    if (hex.size() != 96u) return false;
    for (size_t i = 0; i < 48u; ++i) {
        if (!parse_hex_byte_pair(&hex[i * 2u], outRgb[i])) return false;
    }
    return true;
}

bool compute_pixels_thumb_rgb(
    const uint16_t* pixels,
    int width,
    int height,
    bool isRgb565,
    uint8_t outRgb[48]) {
    if (!pixels || width <= 0 || height <= 0 || !outRgb) return false;
    int idx = 0;
    for (int gy = 0; gy < 4; ++gy) {
        const int y0 = (gy * height) / 4;
        const int y1 = std::max(y0 + 1, ((gy + 1) * height) / 4);
        for (int gx = 0; gx < 4; ++gx) {
            const int x0 = (gx * width) / 4;
            const int x1 = std::max(x0 + 1, ((gx + 1) * width) / 4);
            uint64_t sumR = 0, sumG = 0, sumB = 0;
            const uint64_t cnt = static_cast<uint64_t>(y1 - y0) * static_cast<uint64_t>(x1 - x0);
            for (int y = y0; y < y1; ++y) {
                const uint16_t* row = pixels + static_cast<size_t>(y) * static_cast<size_t>(width);
                for (int x = x0; x < x1; ++x) {
                    uint8_t r8 = 0, g8 = 0, b8 = 0;
                    expand_px16_to_rgba(isRgb565 ? row[x] : static_cast<uint16_t>(row[x] & 0x7FFFu), isRgb565, r8, g8, b8);
                    sumR += r8;
                    sumG += g8;
                    sumB += b8;
                }
            }
            outRgb[idx++] = static_cast<uint8_t>(sumR / cnt);
            outRgb[idx++] = static_cast<uint8_t>(sumG / cnt);
            outRgb[idx++] = static_cast<uint8_t>(sumB / cnt);
        }
    }
    return true;
}

std::string join_windows_path(const std::string& base, const std::string& rel) {
    std::string out = base;
    if (!out.empty() && out.back() != '\\' && out.back() != '/') {
        out.push_back('\\');
    }
    for (char c : rel) {
        out.push_back((c == '/') ? '\\' : c);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Dependency-free RFC 1950/1951 zlib inflate (for 0x6F-compressed SF2\x05 files)
// ---------------------------------------------------------------------------

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    bool read_bits(int n, uint32_t& out) {
        while (bitCount < n) {
            if (bytePos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[bytePos++]) << bitCount;
            bitCount += 8;
        }
        out = bitBuf & ((1u << n) - 1u);
        bitBuf >>= n;
        bitCount -= n;
        return true;
    }

    void align_byte() {
        const int drop = bitCount & 7;
        bitBuf >>= drop;
        bitCount -= drop;
    }

    bool read_aligned_u16(uint16_t& out) {
        align_byte();
        uint32_t v = 0;
        if (!read_bits(16, v)) return false;
        out = static_cast<uint16_t>(v);
        return true;
    }
};

struct HuffTable {
    static constexpr int kMaxBits = 15;
    std::array<uint16_t, kMaxBits + 1> count{};
    std::vector<uint16_t> symbols;

    bool build(const uint8_t* lengths, int numSyms) {
        count.fill(0);
        for (int i = 0; i < numSyms; ++i) {
            if (lengths[i] > kMaxBits) return false;
            ++count[lengths[i]];
        }
        if (count[0] == numSyms) {
            symbols.clear();
            return true;
        }
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        std::array<uint16_t, kMaxBits + 1> offs{};
        uint16_t total = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            offs[len] = total;
            total = static_cast<uint16_t>(total + count[len]);
        }
        symbols.assign(total, 0);
        for (int sym = 0; sym < numSyms; ++sym) {
            const uint8_t l = lengths[sym];
            if (l != 0) {
                symbols[offs[l]++] = static_cast<uint16_t>(sym);
            }
        }
        return true;
    }

    bool decode(BitReader& br, int& outSym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, bit)) return false;
            code = (code << 1) | static_cast<int>(bit);
            const int cnt = static_cast<int>(count[len]);
            if (code - cnt < first) {
                const size_t si = static_cast<size_t>(index + (code - first));
                if (si >= symbols.size()) return false;
                outSym = symbols[si];
                return true;
            }
            index += cnt;
            first = (first + cnt) << 1;
        }
        return false;
    }
};

bool inflate_zlib_stream(const uint8_t* src, size_t srcLen, size_t expectedOut, std::vector<uint8_t>& out) {
    if (!src || srcLen < 6u) return false;
    const uint8_t cmf = src[0];
    const uint8_t flg = src[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u) return false;
    if ((((static_cast<uint32_t>(cmf) << 8) | flg) % 31u) != 0u) return false;
    if ((flg & 0x20u) != 0u) return false; // FDICT unsupported

    BitReader br{src + 2u, srcLen - 2u, 0u, 0u, 0};
    out.clear();
    out.reserve(expectedOut);

    static constexpr uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr uint8_t kCodeLenOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    while (true) {
        uint32_t bfinal = 0, btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) return false;

        if (btype == 0u) {
            uint16_t len = 0, nlen = 0;
            if (!br.read_aligned_u16(len) || !br.read_aligned_u16(nlen)) return false;
            if (static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) return false;
            for (uint16_t i = 0; i < len; ++i) {
                uint32_t b = 0;
                if (!br.read_bits(8, b)) return false;
                if (out.size() >= expectedOut) return false;
                out.push_back(static_cast<uint8_t>(b));
            }
        } else if (btype == 1u || btype == 2u) {
            HuffTable litLenTbl, distTbl;
            if (btype == 1u) {
                uint8_t ll[288];
                for (int i = 0; i <= 143; ++i) ll[i] = 8;
                for (int i = 144; i <= 255; ++i) ll[i] = 9;
                for (int i = 256; i <= 279; ++i) ll[i] = 7;
                for (int i = 280; i <= 287; ++i) ll[i] = 8;
                uint8_t dl[32];
                std::fill(std::begin(dl), std::end(dl), static_cast<uint8_t>(5));
                if (!litLenTbl.build(ll, 288) || !distTbl.build(dl, 32)) return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.read_bits(5, hlit) || !br.read_bits(5, hdist) || !br.read_bits(4, hclen)) return false;
                const int nLit = static_cast<int>(hlit) + 257;
                const int nDist = static_cast<int>(hdist) + 1;
                const int nCode = static_cast<int>(hclen) + 4;
                if (nLit > 286 || nDist > 32) return false;

                uint8_t clLens[19] = {};
                for (int i = 0; i < nCode; ++i) {
                    uint32_t v = 0;
                    if (!br.read_bits(3, v)) return false;
                    clLens[kCodeLenOrder[i]] = static_cast<uint8_t>(v);
                }
                HuffTable clTbl;
                if (!clTbl.build(clLens, 19)) return false;

                std::vector<uint8_t> lengths(static_cast<size_t>(nLit + nDist), 0u);
                int idx = 0;
                while (idx < nLit + nDist) {
                    int sym = 0;
                    if (!clTbl.decode(br, sym)) return false;
                    if (sym < 16) {
                        lengths[static_cast<size_t>(idx++)] = static_cast<uint8_t>(sym);
                    } else if (sym == 16) {
                        if (idx == 0) return false;
                        uint32_t rep = 0;
                        if (!br.read_bits(2, rep)) return false;
                        const int cnt = static_cast<int>(rep) + 3;
                        const uint8_t prev = lengths[static_cast<size_t>(idx - 1)];
                        if (idx + cnt > nLit + nDist) return false;
                        for (int k = 0; k < cnt; ++k) lengths[static_cast<size_t>(idx++)] = prev;
                    } else if (sym == 17) {
                        uint32_t rep = 0;
                        if (!br.read_bits(3, rep)) return false;
                        const int cnt = static_cast<int>(rep) + 3;
                        if (idx + cnt > nLit + nDist) return false;
                        for (int k = 0; k < cnt; ++k) lengths[static_cast<size_t>(idx++)] = 0u;
                    } else if (sym == 18) {
                        uint32_t rep = 0;
                        if (!br.read_bits(7, rep)) return false;
                        const int cnt = static_cast<int>(rep) + 11;
                        if (idx + cnt > nLit + nDist) return false;
                        for (int k = 0; k < cnt; ++k) lengths[static_cast<size_t>(idx++)] = 0u;
                    } else {
                        return false;
                    }
                }
                if (!litLenTbl.build(lengths.data(), nLit) ||
                    !distTbl.build(lengths.data() + nLit, nDist)) {
                    return false;
                }
            }

            while (true) {
                int sym = 0;
                if (!litLenTbl.decode(br, sym)) return false;
                if (sym < 256) {
                    if (out.size() >= expectedOut) return false;
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    const int lenIdx = sym - 257;
                    if (lenIdx < 0 || lenIdx >= 29) return false;
                    uint32_t extra = 0;
                    if (kLenExtra[lenIdx] > 0 && !br.read_bits(kLenExtra[lenIdx], extra)) return false;
                    const size_t matchLen = static_cast<size_t>(kLenBase[lenIdx] + extra);

                    int distSym = 0;
                    if (!distTbl.decode(br, distSym) || distSym < 0 || distSym >= 30) return false;
                    uint32_t distEx = 0;
                    if (kDistExtra[distSym] > 0 && !br.read_bits(kDistExtra[distSym], distEx)) return false;
                    const size_t dist = static_cast<size_t>(kDistBase[distSym] + distEx);
                    if (dist == 0u || dist > out.size() || out.size() + matchLen > expectedOut) return false;
                    for (size_t k = 0; k < matchLen; ++k) {
                        out.push_back(out[out.size() - dist]);
                    }
                }
            }
        } else {
            return false;
        }

        if (bfinal != 0u) break;
    }

    return out.size() == expectedOut;
}

// Active runtime HD state (protected by g_hdMutex)
std::mutex g_hdMutex;
std::string g_hdGameRoot;
BucketBManifest g_manifest;
std::vector<HdQuadDraw> g_pendingQuads;
std::vector<HdQuadDraw> g_lastCommittedQuads;
std::string g_activeMapDatStem;
uint32_t g_lastFbChecksum = 0;
std::atomic<bool> g_hdReady{false};
std::atomic<uint64_t> g_statQuadsEmitted{0};

} // namespace

bool is_forbidden_bucket_c_asset(const std::string& container, const std::string& entryPath) {
    std::string cNorm = lower_ascii(container);
    for (char& c : cNorm) {
        if (c == '\\') c = '/';
    }
    std::string eNorm = lower_ascii(entryPath);
    for (char& c : eNorm) {
        if (c == '\\') c = '/';
    }

    const std::string cName = basename_lower(cNorm);
    for (const char* forbidden : kForbiddenBucketCDats) {
        if (cName == forbidden) return true;
    }

    const std::string cWrap = "/" + cNorm;
    const std::string eWrap = "/" + eNorm;
    const std::string eStem = stem_lower(eNorm);

    // Combat sprites/floors/VFX under Fight/ are strictly Bucket C,
    // except the two audited 2D illustrated Fight/Itf cards (ITF_0012, ITF_0210).
    if (cWrap.find("/fight/") != std::string::npos || eWrap.find("/fight/") != std::string::npos) {
        const bool isAllowedItf2d =
            (eWrap.find("/fight/itf/") != std::string::npos) &&
            (eStem == "itf_0012" || eStem == "itf_0210");
        if (!isAllowedItf2d) {
            return true;
        }
    }

    // All Map/*.SF2 sprites/props are strictly Bucket C.
    const bool isSf2 = eNorm.size() >= 4u && eNorm.compare(eNorm.size() - 4u, 4u, ".sf2") == 0;
    if (isSf2 && (cWrap.find("/map/") != std::string::npos || eWrap.find("/map/") != std::string::npos)) {
        return true;
    }

    // Inside menusdir.DAT or loose Multimedia/menus/, ONLY the 12 audited 2D illustrated stems are 4x-eligible.
    if (cName == "menusdir.dat" || eWrap.find("/menus/") != std::string::npos) {
        if (!is_allowed_menu_2d_stem(eStem)) {
            return true;
        }
    }

    // Inside Sys.DAT, ONLY dialogue portrait busts matching `^\d+-2$` are Bucket B 2D art.
    if (cName == "sys.dat" && !is_portrait_bust_stem(eStem)) {
        return true;
    }

    return false;
}

bool decompress_sf2_to_uncompressed(
    const uint8_t* sf2Buf,
    size_t maxBytes,
    std::vector<uint8_t>& outUncompressed) {
    outUncompressed.clear();
    if (!sf2Buf || maxBytes < kSf2HeaderSize) return false;
    if (sf2Buf[0] != 'S' || sf2Buf[1] != 'F' || sf2Buf[2] != '2' || sf2Buf[3] != 0x05u) return false;

    const uint8_t comp = sf2Buf[0x0Bu];
    if (comp == kSf2CompNone) {
        outUncompressed.assign(sf2Buf, sf2Buf + maxBytes);
        return true;
    }
    if (comp != kSf2CompZlib) return false;
    if (maxBytes < kSf2HeaderSize + 14u) return false;

    uint32_t u1 = 0, u2 = 0;
    std::memcpy(&u1, sf2Buf + kSf2HeaderSize, 4u);
    std::memcpy(&u2, sf2Buf + kSf2HeaderSize + 4u, 4u);
    if (u1 != u2 || u1 < kSf2HeaderSize || u1 > 64u * 1024u * 1024u) return false;

    const size_t bodySize = static_cast<size_t>(u1 - kSf2HeaderSize);
    std::vector<uint8_t> body;
    if (!inflate_zlib_stream(sf2Buf + kSf2HeaderSize + 8u, maxBytes - (kSf2HeaderSize + 8u), bodySize, body)) {
        return false;
    }

    outUncompressed.resize(kSf2HeaderSize + bodySize);
    std::memcpy(outUncompressed.data(), sf2Buf, kSf2HeaderSize);
    outUncompressed[0x0Bu] = kSf2CompNone;
    if (bodySize > 0u) {
        std::memcpy(outUncompressed.data() + kSf2HeaderSize, body.data(), bodySize);
    }
    return true;
}

bool compute_sf2_fingerprint(
    const uint8_t* sf2Buf,
    size_t maxBytes,
    bool isRgb565Tiles,
    Sf2Fingerprint& outFp) {
    if (!sf2Buf || maxBytes < kSf2HeaderSize) return false;
    if (sf2Buf[0] != 'S' || sf2Buf[1] != 'F' || sf2Buf[2] != '2' || sf2Buf[3] != 0x05u) return false;

    std::vector<uint8_t> inflated;
    if (sf2Buf[0x0Bu] == kSf2CompZlib) {
        if (!decompress_sf2_to_uncompressed(sf2Buf, maxBytes, inflated)) return false;
        sf2Buf = inflated.data();
        maxBytes = inflated.size();
    }

    uint16_t hdrSz = 0, tileW = 0, tileH = 0;
    std::memcpy(&hdrSz, sf2Buf + 0x05u, 2u);
    std::memcpy(&tileW, sf2Buf + 0x07u, 2u);
    std::memcpy(&tileH, sf2Buf + 0x09u, 2u);
    const uint8_t comp = sf2Buf[0x0Bu];
    if (hdrSz != kSf2HeaderSize || comp != kSf2CompNone || tileW == 0u || tileH == 0u) return false;

    uint16_t animCnt = 0, frmCnt = 0, tileCnt = 0;
    uint32_t animOff = 0, animSz = 0, frmOff = 0, frmSz = 0, tileOff = 0, tileSz = 0;
    std::memcpy(&animCnt, sf2Buf + 0x14u, 2u);
    std::memcpy(&animOff, sf2Buf + 0x16u, 4u);
    std::memcpy(&animSz, sf2Buf + 0x1Au, 4u);
    std::memcpy(&frmCnt, sf2Buf + 0x1Eu, 2u);
    std::memcpy(&frmOff, sf2Buf + 0x20u, 4u);
    std::memcpy(&frmSz, sf2Buf + 0x24u, 4u);
    std::memcpy(&tileCnt, sf2Buf + 0x28u, 2u);
    std::memcpy(&tileOff, sf2Buf + 0x2Au, 4u);
    std::memcpy(&tileSz, sf2Buf + 0x2Eu, 4u);

    uint32_t span = kSf2HeaderSize;
    auto check_sec = [&](uint16_t cnt, uint32_t off, uint32_t sz) -> bool {
        if (cnt == 0u && sz == 0u) return true;
        if (!range_within(off, sz, maxBytes)) return false;
        const uint64_t end = static_cast<uint64_t>(off) + static_cast<uint64_t>(sz);
        if (end > 64ull * 1024ull * 1024ull) return false;
        if (static_cast<uint32_t>(end) > span) span = static_cast<uint32_t>(end);
        return true;
    };
    if (!check_sec(animCnt, animOff, animSz) ||
        !check_sec(frmCnt, frmOff, frmSz) ||
        !check_sec(tileCnt, tileOff, tileSz)) {
        return false;
    }

    const uint8_t zero1 = 0u;
    const uint8_t zero4[4] = {0u, 0u, 0u, 0u};
    uint32_t hCrc = 0xFFFFFFFFu;
    hCrc = crc32_update(hCrc, sf2Buf, 0x0Bu);
    hCrc = crc32_update(hCrc, &zero1, 1u);
    hCrc = crc32_update(hCrc, sf2Buf + 0x0Cu, 0x427Cu - 0x0Cu);
    hCrc = crc32_update(hCrc, zero4, 4u);
    hCrc = crc32_update(hCrc, sf2Buf + 0x4280u, kSf2HeaderSize - 0x4280u);
    hCrc ^= 0xFFFFFFFFu;

    uint32_t sCrc = 0xFFFFFFFFu;
    if (animSz > 0u) sCrc = crc32_update(sCrc, sf2Buf + animOff, animSz);
    if (frmSz > 0u) sCrc = crc32_update(sCrc, sf2Buf + frmOff, frmSz);
    sCrc ^= 0xFFFFFFFFu;

    uint32_t tCrc = 0xFFFFFFFFu;
    if (tileCnt > 0u) {
        if (!range_within(tileOff, static_cast<uint64_t>(tileCnt) * 4ull, maxBytes)) return false;
        for (uint16_t t = 0; t < tileCnt; ++t) {
            uint32_t tOff = 0;
            std::memcpy(&tOff, sf2Buf + tileOff + static_cast<size_t>(t) * 4u, 4u);
            size_t pos = tOff;
            if (pos >= maxBytes) return false;
            for (uint16_t ty = 0; ty < tileH; ++ty) {
                uint16_t tx = 0;
                while (tx < tileW) {
                    if (pos >= maxBytes) return false;
                    const uint8_t ctrl = sf2Buf[pos++];
                    tCrc = crc32_update(tCrc, &ctrl, 1u);
                    const uint16_t cnt = static_cast<uint16_t>((ctrl & 0x3Fu) + 1u);
                    if (tx + cnt > tileW) return false;
                    const uint8_t tag = static_cast<uint8_t>(ctrl >> 6);
                    if (tag == 1u) {
                        // Transparent skip
                    } else if (tag == 3u) {
                        if (!range_within(pos, 2ull, maxBytes)) return false;
                        uint16_t px = 0;
                        std::memcpy(&px, sf2Buf + pos, 2u);
                        pos += 2u;
                        const uint16_t canon = isRgb565Tiles ? rgb565_to_canonical_rgb555(px) : static_cast<uint16_t>(px & 0x7FFFu);
                        const uint8_t le[2] = {static_cast<uint8_t>(canon & 0xFFu), static_cast<uint8_t>(canon >> 8)};
                        tCrc = crc32_update(tCrc, le, 2u);
                    } else {
                        if (!range_within(pos, static_cast<uint64_t>(cnt) * 2ull, maxBytes)) return false;
                        for (uint16_t k = 0; k < cnt; ++k) {
                            uint16_t px = 0;
                            std::memcpy(&px, sf2Buf + pos, 2u);
                            pos += 2u;
                            const uint16_t canon = isRgb565Tiles ? rgb565_to_canonical_rgb555(px) : static_cast<uint16_t>(px & 0x7FFFu);
                            const uint8_t le[2] = {static_cast<uint8_t>(canon & 0xFFu), static_cast<uint8_t>(canon >> 8)};
                            tCrc = crc32_update(tCrc, le, 2u);
                        }
                    }
                    tx = static_cast<uint16_t>(tx + cnt);
                }
            }
        }
    }
    tCrc ^= 0xFFFFFFFFu;

    outFp.spanSize = span;
    outFp.hdrCrc32 = hCrc;
    outFp.structCrc32 = sCrc;
    outFp.tileCrc32 = tCrc;
    return true;
}

bool decode_sf2_frame_1x(
    const uint8_t* sf2Buf,
    size_t maxBytes,
    uint32_t frameIdx,
    bool isRgb565Tiles,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outRgb16,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8) {
    outW = 0;
    outH = 0;
    outRgb16.clear();
    outOpaque.clear();
    outRgba8.clear();
    if (!sf2Buf || maxBytes < kSf2HeaderSize) return false;
    if (sf2Buf[0] != 'S' || sf2Buf[1] != 'F' || sf2Buf[2] != '2' || sf2Buf[3] != 0x05u) return false;

    std::vector<uint8_t> inflated;
    if (sf2Buf[0x0Bu] == kSf2CompZlib) {
        if (!decompress_sf2_to_uncompressed(sf2Buf, maxBytes, inflated)) return false;
        sf2Buf = inflated.data();
        maxBytes = inflated.size();
    }

    uint16_t tileW = 0, tileH = 0, frmCnt = 0, tileCnt = 0;
    uint32_t frmTblOff = 0, tileTblOff = 0;
    std::memcpy(&tileW, sf2Buf + 0x07u, 2u);
    std::memcpy(&tileH, sf2Buf + 0x09u, 2u);
    std::memcpy(&frmCnt, sf2Buf + 0x1Eu, 2u);
    std::memcpy(&frmTblOff, sf2Buf + 0x20u, 4u);
    std::memcpy(&tileCnt, sf2Buf + 0x28u, 2u);
    std::memcpy(&tileTblOff, sf2Buf + 0x2Au, 4u);
    if (tileW == 0u || tileH == 0u || frameIdx >= frmCnt) return false;
    if (!range_within(frmTblOff, static_cast<uint64_t>(frmCnt) * 4ull, maxBytes)) return false;
    if (!range_within(tileTblOff, static_cast<uint64_t>(tileCnt) * 4ull, maxBytes)) return false;

    uint32_t frmOff = 0;
    std::memcpy(&frmOff, sf2Buf + frmTblOff + static_cast<size_t>(frameIdx) * 4u, 4u);
    if (!range_within(frmOff, 24ull, maxBytes)) return false;

    uint16_t cols = 0, rows = 0;
    std::memcpy(&cols, sf2Buf + frmOff, 2u);
    std::memcpy(&rows, sf2Buf + frmOff + 2u, 2u);
    const uint64_t nCells = static_cast<uint64_t>(cols) * static_cast<uint64_t>(rows);
    if (cols == 0u || rows == 0u || !range_within(static_cast<uint64_t>(frmOff) + 24ull, nCells * 2ull, maxBytes)) {
        return false;
    }

    const uint64_t w64 = static_cast<uint64_t>(cols) * static_cast<uint64_t>(tileW);
    const uint64_t h64 = static_cast<uint64_t>(rows) * static_cast<uint64_t>(tileH);
    if (w64 == 0ull || h64 == 0ull || w64 > 2048ull || h64 > 2048ull) return false;

    outW = static_cast<int>(w64);
    outH = static_cast<int>(h64);
    const size_t totalPx = static_cast<size_t>(outW) * static_cast<size_t>(outH);
    outRgb16.assign(totalPx, 0u);
    outOpaque.assign(totalPx, 0u);
    outRgba8.assign(totalPx * 4u, 0u);

    for (uint16_t r = 0; r < rows; ++r) {
        for (uint16_t c = 0; c < cols; ++c) {
            int16_t tidx = -1;
            std::memcpy(&tidx, sf2Buf + frmOff + 24u + (static_cast<size_t>(r) * cols + c) * 2u, 2u);
            if (tidx < 0) continue;
            if (static_cast<uint16_t>(tidx) >= tileCnt) return false;

            uint32_t tileOff = 0;
            std::memcpy(&tileOff, sf2Buf + tileTblOff + static_cast<size_t>(tidx) * 4u, 4u);
            size_t pos = tileOff;
            if (pos >= maxBytes) return false;

            for (uint16_t ty = 0; ty < tileH; ++ty) {
                const int dy = static_cast<int>(r) * static_cast<int>(tileH) + static_cast<int>(ty);
                uint16_t tx = 0;
                while (tx < tileW) {
                    if (pos >= maxBytes) return false;
                    const uint8_t ctrl = sf2Buf[pos++];
                    const uint16_t cnt = static_cast<uint16_t>((ctrl & 0x3Fu) + 1u);
                    if (tx + cnt > tileW) return false;
                    const uint8_t tag = static_cast<uint8_t>(ctrl >> 6);

                    if (tag == 1u) {
                        // Transparent skip
                    } else if (tag == 3u) {
                        if (!range_within(pos, 2ull, maxBytes)) return false;
                        uint16_t px = 0;
                        std::memcpy(&px, sf2Buf + pos, 2u);
                        pos += 2u;
                        const uint16_t masked = isRgb565Tiles ? px : static_cast<uint16_t>(px & 0x7FFFu);
                        uint8_t r8 = 0, g8 = 0, b8 = 0;
                        expand_px16_to_rgba(masked, isRgb565Tiles, r8, g8, b8);
                        for (uint16_t k = 0; k < cnt; ++k) {
                            const int dx = static_cast<int>(c) * static_cast<int>(tileW) + static_cast<int>(tx + k);
                            const size_t idx = static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx);
                            outRgb16[idx] = masked;
                            outOpaque[idx] = 1u;
                            outRgba8[idx * 4u + 0u] = r8;
                            outRgba8[idx * 4u + 1u] = g8;
                            outRgba8[idx * 4u + 2u] = b8;
                            outRgba8[idx * 4u + 3u] = 255u;
                        }
                    } else {
                        if (!range_within(pos, static_cast<uint64_t>(cnt) * 2ull, maxBytes)) return false;
                        for (uint16_t k = 0; k < cnt; ++k) {
                            uint16_t px = 0;
                            std::memcpy(&px, sf2Buf + pos, 2u);
                            pos += 2u;
                            const uint16_t masked = isRgb565Tiles ? px : static_cast<uint16_t>(px & 0x7FFFu);
                            uint8_t r8 = 0, g8 = 0, b8 = 0;
                            expand_px16_to_rgba(masked, isRgb565Tiles, r8, g8, b8);
                            const int dx = static_cast<int>(c) * static_cast<int>(tileW) + static_cast<int>(tx + k);
                            const size_t idx = static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx);
                            outRgb16[idx] = masked;
                            outOpaque[idx] = 1u;
                            outRgba8[idx * 4u + 0u] = r8;
                            outRgba8[idx * 4u + 1u] = g8;
                            outRgba8[idx * 4u + 2u] = b8;
                            outRgba8[idx * 4u + 3u] = 255u;
                        }
                    }
                    tx = static_cast<uint16_t>(tx + cnt);
                }
            }
        }
    }
    return true;
}

void plan_backdrop_visible_tiles(
    int imgW1x,
    int imgH1x,
    int tileW1xCfg,
    int tileH1xCfg,
    int camX,
    int camY,
    int viewW,
    int viewH,
    std::vector<BackdropTileSlice>& outSlices) {
    outSlices.clear();
    if (imgW1x <= 0 || imgH1x <= 0 || viewW <= 0 || viewH <= 0) return;

    const int maxTile1x = kMaxHdTileDim4x / 4;
    const int tw = std::clamp((tileW1xCfg > 0) ? tileW1xCfg : kDefaultBackdropTile1x, 64, maxTile1x);
    const int th = std::clamp((tileH1xCfg > 0) ? tileH1xCfg : kDefaultBackdropTile1x, 64, maxTile1x);

    const int visX0 = std::max(0, camX);
    const int visY0 = std::max(0, camY);
    const int visX1 = std::min(imgW1x, camX + viewW);
    const int visY1 = std::min(imgH1x, camY + viewH);
    if (visX0 >= visX1 || visY0 >= visY1) return;

    const int tx0 = visX0 / tw;
    const int tx1 = (visX1 - 1) / tw;
    const int ty0 = visY0 / th;
    const int ty1 = (visY1 - 1) / th;

    for (int ty = ty0; ty <= ty1; ++ty) {
        const int tileY = ty * th;
        const int tileH = std::min(th, imgH1x - tileY);
        const int iy0 = std::max(visY0, tileY);
        const int iy1 = std::min(visY1, tileY + tileH);
        if (iy0 >= iy1) continue;

        for (int tx = tx0; tx <= tx1; ++tx) {
            const int tileX = tx * tw;
            const int tileW = std::min(tw, imgW1x - tileX);
            const int ix0 = std::max(visX0, tileX);
            const int ix1 = std::min(visX1, tileX + tileW);
            if (ix0 >= ix1) continue;

            BackdropTileSlice sl{};
            sl.tx = tx;
            sl.ty = ty;
            sl.tileX1x = tileX;
            sl.tileY1x = tileY;
            sl.tileW1x = tileW;
            sl.tileH1x = tileH;
            sl.srcX = ix0 - tileX;
            sl.srcY = iy0 - tileY;
            sl.clipW = ix1 - ix0;
            sl.clipH = iy1 - iy0;
            sl.dstX = ix0 - camX;
            sl.dstY = iy0 - camY;
            outSlices.push_back(sl);
        }
    }
}

bool build_backdrop_tile_1x_ref(
    const uint16_t* fullPixels16,
    int fullW,
    int fullH,
    int tileX1x,
    int tileY1x,
    int tileW1x,
    int tileH1x,
    SurfacePixelFormat fmt,
    int32_t colorKey,
    std::vector<uint16_t>& outRgb16,
    std::vector<uint8_t>& outOpaque,
    std::vector<uint8_t>& outRgba8) {
    outRgb16.clear();
    outOpaque.clear();
    outRgba8.clear();
    if (!fullPixels16 || fullW <= 0 || fullH <= 0 || tileW1x <= 0 || tileH1x <= 0) return false;
    if (tileX1x < 0 || tileY1x < 0 || tileX1x + tileW1x > fullW || tileY1x + tileH1x > fullH) return false;

    const bool isRgb565 = (fmt == SurfacePixelFormat::Rgb565);
    const size_t nPx = static_cast<size_t>(tileW1x) * static_cast<size_t>(tileH1x);
    outRgb16.assign(nPx, 0u);
    outOpaque.assign(nPx, 0u);
    outRgba8.assign(nPx * 4u, 0u);

    for (int y = 0; y < tileH1x; ++y) {
        const uint16_t* srcRow = fullPixels16 + static_cast<size_t>(tileY1x + y) * static_cast<size_t>(fullW) + tileX1x;
        const size_t dstRowOff = static_cast<size_t>(y) * static_cast<size_t>(tileW1x);
        for (int x = 0; x < tileW1x; ++x) {
            const uint16_t raw = srcRow[x];
            const uint16_t masked = isRgb565 ? raw : static_cast<uint16_t>(raw & 0x7FFFu);
            const size_t idx = dstRowOff + static_cast<size_t>(x);
            if (colorKey >= 0 && static_cast<int32_t>(masked) == colorKey) {
                continue;
            }
            outRgb16[idx] = masked;
            outOpaque[idx] = 1u;
            uint8_t r8 = 0, g8 = 0, b8 = 0;
            expand_px16_to_rgba(masked, isRgb565, r8, g8, b8);
            outRgba8[idx * 4u + 0u] = r8;
            outRgba8[idx * 4u + 1u] = g8;
            outRgba8[idx * 4u + 2u] = b8;
            outRgba8[idx * 4u + 3u] = 255u;
        }
    }
    return true;
}

bool parse_bucket_b_manifest_json(
    const std::string& jsonText,
    BucketBManifest& outManifest,
    std::string* outReason) {
    outManifest = BucketBManifest{};
    std::string body = jsonText;
    if (body.size() >= 3 &&
        static_cast<unsigned char>(body[0]) == 0xEFu &&
        static_cast<unsigned char>(body[1]) == 0xBBu &&
        static_cast<unsigned char>(body[2]) == 0xBFu) {
        body.erase(0, 3);
    }

    JsonCursor cur{body, 0};
    if (!cur.consume('{')) {
        if (outReason) *outReason = "Invalid bucket_b_manifest.json root object";
        return false;
    }

    if (!cur.consume('}')) {
        while (true) {
            std::string rootKey;
            if (!cur.parse_string(rootKey) || !cur.consume(':')) {
                if (outReason) *outReason = "Malformed root key in bucket_b_manifest.json";
                return false;
            }

            if (rootKey == "sf2_entries") {
                if (!cur.consume('[')) return false;
                if (!cur.consume(']')) {
                    while (true) {
                        if (!cur.consume('{')) return false;
                        BucketBSf2Entry e{};
                        std::string bucket;
                        bool upscale4x = false;
                        if (!cur.consume('}')) {
                            while (true) {
                                std::string fk;
                                if (!cur.parse_string(fk) || !cur.consume(':')) return false;
                                if (fk == "container") {
                                    if (!cur.parse_string(e.container)) return false;
                                } else if (fk == "entry_path") {
                                    if (!cur.parse_string(e.entryPath)) return false;
                                } else if (fk == "bucket") {
                                    if (!cur.parse_string(bucket)) return false;
                                } else if (fk == "upscale_4x") {
                                    if (!cur.parse_bool(upscale4x)) return false;
                                } else if (fk == "lang") {
                                    if (!cur.parse_string(e.lang)) return false;
                                } else if (fk == "hd_dir") {
                                    if (!cur.parse_string(e.hdDir)) return false;
                                } else if (fk == "fallback_hd_dir") {
                                    if (!cur.parse_string(e.fallbackHdDir)) return false;
                                } else if (fk == "span_size") {
                                    if (!cur.parse_uint32(e.fp.spanSize)) return false;
                                } else if (fk == "hdr_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, e.fp.hdrCrc32)) return false;
                                } else if (fk == "struct_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, e.fp.structCrc32)) return false;
                                } else if (fk == "tile_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, e.fp.tileCrc32)) return false;
                                } else if (fk == "frame_count") {
                                    if (!cur.parse_uint32(e.frameCount)) return false;
                                } else if (fk == "width") {
                                    if (!cur.parse_int(e.width)) return false;
                                } else if (fk == "height") {
                                    if (!cur.parse_int(e.height)) return false;
                                } else {
                                    if (!cur.skip_value()) return false;
                                }
                                if (cur.consume('}')) break;
                                if (!cur.consume(',')) return false;
                            }
                        }

                        if (is_forbidden_bucket_c_asset(e.container, e.entryPath) ||
                            (bucket != "B" && bucket != "A") || !upscale4x) {
                            if (outReason) {
                                *outReason = "Rejected forbidden Bucket-C SF2 entry: " + e.container + ":" + e.entryPath;
                            }
                            return false;
                        }
                        if (e.fp.spanSize >= kSf2HeaderSize && !e.hdDir.empty() && e.frameCount > 0u) {
                            e.assetId = static_cast<uint32_t>(outManifest.sf2Entries.size());
                            outManifest.sf2Entries.push_back(e);
                            outManifest.sf2ByFp[e.fp] = e.assetId;
                        }
                        if (cur.consume(']')) break;
                        if (!cur.consume(',')) return false;
                    }
                }
            } else if (rootKey == "jpg_entries") {
                if (!cur.consume('[')) return false;
                if (!cur.consume(']')) {
                    while (true) {
                        if (!cur.consume('{')) return false;
                        BucketBJpgEntry j{};
                        std::string bucket;
                        bool upscale4x = false;
                        if (!cur.consume('}')) {
                            while (true) {
                                std::string fk;
                                if (!cur.parse_string(fk) || !cur.consume(':')) return false;
                                if (fk == "container") {
                                    if (!cur.parse_string(j.container)) return false;
                                } else if (fk == "entry_path") {
                                    if (!cur.parse_string(j.entryPath)) return false;
                                } else if (fk == "basename_lower") {
                                    if (!cur.parse_string(j.basenameLower)) return false;
                                } else if (fk == "bucket") {
                                    if (!cur.parse_string(bucket)) return false;
                                } else if (fk == "upscale_4x") {
                                    if (!cur.parse_bool(upscale4x)) return false;
                                } else if (fk == "hd_dir") {
                                    if (!cur.parse_string(j.hdDir)) return false;
                                } else if (fk == "jpg_crc32") {
                                    std::string s;
                                    if (!cur.parse_string(s) || !parse_hex_u32(s, j.jpgCrc32)) return false;
                                } else if (fk == "thumb_rgb") {
                                    std::string s;
                                    if (!cur.parse_string(s)) return false;
                                    j.hasThumbRgb = parse_hex_thumb_rgb(s, j.thumbRgb);
                                } else if (fk == "width") {
                                    if (!cur.parse_int(j.width)) return false;
                                } else if (fk == "height") {
                                    if (!cur.parse_int(j.height)) return false;
                                } else if (fk == "tile_w_1x") {
                                    if (!cur.parse_int(j.tileW1x)) return false;
                                } else if (fk == "tile_h_1x") {
                                    if (!cur.parse_int(j.tileH1x)) return false;
                                } else if (fk == "tile_cols") {
                                    if (!cur.parse_int(j.tileCols)) return false;
                                } else if (fk == "tile_rows") {
                                    if (!cur.parse_int(j.tileRows)) return false;
                                } else if (fk == "generated") {
                                    if (!cur.parse_bool(j.generated)) return false;
                                } else {
                                    if (!cur.skip_value()) return false;
                                }
                                if (cur.consume('}')) break;
                                if (!cur.consume(',')) return false;
                            }
                        }

                        if (is_forbidden_bucket_c_asset(j.container, j.entryPath) || bucket != "B" || !upscale4x) {
                            if (outReason) {
                                *outReason = "Rejected forbidden Bucket-C JPG entry: " + j.container + ":" + j.entryPath;
                            }
                            return false;
                        }
                        if (j.basenameLower.empty() && !j.entryPath.empty()) {
                            j.basenameLower = basename_lower(j.entryPath);
                        }
                        j.containerStemLower =
                            (j.container == "<loose>") ? std::string("loose") : stem_lower(j.container);
                        if (!j.basenameLower.empty() && j.width > 0 && j.height > 0 && !j.hdDir.empty()) {
                            j.assetId = static_cast<uint32_t>(outManifest.jpgEntries.size());
                            outManifest.jpgEntries.push_back(j);
                            outManifest.jpgByKey[JpgBackdropKey{j.basenameLower, j.width, j.height}].push_back(j.assetId);
                        }
                        if (cur.consume(']')) break;
                        if (!cur.consume(',')) return false;
                    }
                }
            } else {
                if (!cur.skip_value()) return false;
            }

            if (cur.consume('}')) break;
            if (!cur.consume(',')) return false;
        }
    }

    if (outManifest.sf2Entries.empty() && outManifest.jpgEntries.empty()) {
        if (outReason) *outReason = "No Bucket-B entries parsed from bucket_b_manifest.json";
        return false;
    }
    return true;
}

bool load_bucket_b_manifest_file(
    const std::string& manifestPath,
    BucketBManifest& outManifest,
    std::string* outReason) {
    std::ifstream ifs(manifestPath, std::ios::binary);
    if (!ifs) {
        if (outReason) *outReason = "Bucket-B manifest not found: " + manifestPath;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parse_bucket_b_manifest_json(oss.str(), outManifest, outReason);
}

namespace {

bool copy_wic_frame_rgba8(
    IWICImagingFactory* factory,
    IWICBitmapDecoder* decoder,
    int maxDim,
    int& outW,
    int& outH,
    std::vector<uint8_t>& outRgba8) {
    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (!factory || !decoder) return false;
    if (FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(
            frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }
    UINT w = 0, h = 0;
    if (FAILED(converter->GetSize(&w, &h)) ||
        w == 0u || h == 0u ||
        w > static_cast<UINT>(maxDim) ||
        h > static_cast<UINT>(maxDim)) {
        return false;
    }
    const UINT stride = w * 4u;
    outRgba8.resize(static_cast<size_t>(stride) * static_cast<size_t>(h));
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(outRgba8.size()), outRgba8.data()))) {
        outRgba8.clear();
        return false;
    }
    outW = static_cast<int>(w);
    outH = static_cast<int>(h);
    return true;
}

} // namespace

bool load_png_rgba8_wic(const std::wstring& path, int& outW, int& outH, std::vector<uint8_t>& outRgba8) {
    outW = 0;
    outH = 0;
    outRgba8.clear();
    if (path.empty()) return false;

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didInit = SUCCEEDED(hrCo);

    bool ok = false;
    {
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) {
            ok = copy_wic_frame_rgba8(factory.Get(), decoder.Get(), kMaxHdTileDim4x, outW, outH, outRgba8);
        }
    }

    if (didInit) {
        CoUninitialize();
    }
    if (!ok) {
        outRgba8.clear();
    }
    return ok;
}

bool decode_jpg_memory_1x_wic(
    const uint8_t* jpgBytes,
    size_t jpgSize,
    SurfacePixelFormat fmt,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outPixels16) {
    outW = 0;
    outH = 0;
    outPixels16.clear();
    if (!jpgBytes || jpgSize == 0u || jpgSize > static_cast<size_t>(MAXDWORD)) return false;

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool didInit = SUCCEEDED(hrCo);

    std::vector<uint8_t> rgba8;
    bool ok = false;
    {
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        Microsoft::WRL::ComPtr<IWICStream> stream;
        Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
            SUCCEEDED(factory->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(jpgBytes), static_cast<DWORD>(jpgSize))) &&
            SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder))) {
            ok = copy_wic_frame_rgba8(factory.Get(), decoder.Get(), kMaxD3D11TextureDim, outW, outH, rgba8);
        }
    }
    if (didInit) {
        CoUninitialize();
    }
    if (!ok) return false;

    const bool is565 = (fmt == SurfacePixelFormat::Rgb565);
    const size_t nPx = static_cast<size_t>(outW) * static_cast<size_t>(outH);
    outPixels16.resize(nPx);
    for (size_t i = 0; i < nPx; ++i) {
        const uint8_t r = rgba8[i * 4u + 0u];
        const uint8_t g = rgba8[i * 4u + 1u];
        const uint8_t b = rgba8[i * 4u + 2u];
        if (is565) {
            outPixels16[i] = static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        } else {
            outPixels16[i] = static_cast<uint16_t>(((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3));
        }
    }
    return true;
}

std::shared_ptr<HdPictureData> load_jpg_hd_tile(
    const BucketBManifest& manifest,
    const std::string& gameRootDir,
    uint32_t assetId,
    int tx,
    int ty,
    int tileX1x,
    int tileY1x,
    int tileW1x,
    int tileH1x,
    const uint16_t* fullPixels16,
    int fullW,
    int fullH,
    SurfacePixelFormat fmt) {
    if (assetId >= manifest.jpgEntries.size() || gameRootDir.empty() || !fullPixels16) return nullptr;
    const BucketBJpgEntry& entry = manifest.jpgEntries[assetId];
    if (!entry.generated || entry.hdDir.empty() || tx < 0 || ty < 0) return nullptr;

    char pngName[48];
    std::snprintf(pngName, sizeof(pngName), "t_%d_%d.png", tx, ty);
    const std::string pngPath = join_windows_path(join_windows_path(gameRootDir, entry.hdDir), pngName);

    int w4 = 0, h4 = 0;
    std::vector<uint8_t> rgba4;
    if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) {
        return nullptr;
    }
    if (w4 != tileW1x * 4 || h4 != tileH1x * 4) {
        return nullptr;
    }

    auto pic = std::make_shared<HdPictureData>();
    const bool isRgb565 = (fmt == SurfacePixelFormat::Rgb565);
    pic->cacheKey =
        (1ull << 63) |
        (static_cast<uint64_t>(isRgb565 ? 1u : 0u) << 62) |
        (static_cast<uint64_t>(assetId) << 16) |
        (static_cast<uint64_t>(ty & 0xFF) << 8) |
        static_cast<uint64_t>(tx & 0xFF);
    pic->width1x = tileW1x;
    pic->height1x = tileH1x;
    pic->width4x = w4;
    pic->height4x = h4;
    pic->rgba4x = std::move(rgba4);
    pic->pixelFormat = fmt;

    if (!build_backdrop_tile_1x_ref(
            fullPixels16, fullW, fullH, tileX1x, tileY1x, tileW1x, tileH1x,
            fmt, -1, pic->refRgb16, pic->refOpaque, pic->refRgba1x)) {
        return nullptr;
    }
    return pic;
}

std::shared_ptr<HdPictureData> load_sf2_hd_picture(
    const BucketBManifest& manifest,
    const std::string& gameRootDir,
    uint32_t assetId,
    uint32_t frameIdx,
    const uint8_t* sf2Buf,
    size_t sf2Size,
    SurfacePixelFormat fmt) {
    if (assetId >= manifest.sf2Entries.size() || !sf2Buf || sf2Size < kSf2HeaderSize) return nullptr;
    const BucketBSf2Entry& entry = manifest.sf2Entries[assetId];
    if (frameIdx >= entry.frameCount) return nullptr;

    char pngName[32];
    std::snprintf(pngName, sizeof(pngName), "f%03u.png", frameIdx);
    std::string pngPath = join_windows_path(join_windows_path(gameRootDir, entry.hdDir), pngName);
    int w4 = 0, h4 = 0;
    std::vector<uint8_t> rgba4;
    if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) {
        if (entry.fallbackHdDir.empty()) return nullptr;
        pngPath = join_windows_path(join_windows_path(gameRootDir, entry.fallbackHdDir), pngName);
        if (!load_png_rgba8_wic(utf8_to_wstring(pngPath), w4, h4, rgba4)) return nullptr;
    }

    auto pic = std::make_shared<HdPictureData>();
    const bool isRgb565 = (fmt == SurfacePixelFormat::Rgb565);
    pic->cacheKey =
        (static_cast<uint64_t>(isRgb565 ? 1u : 0u) << 62) |
        (static_cast<uint64_t>(assetId) << 16) |
        static_cast<uint64_t>(frameIdx & 0xFFFFu);
    pic->width4x = w4;
    pic->height4x = h4;
    pic->rgba4x = std::move(rgba4);
    pic->pixelFormat = fmt;

    // SF2 tiles are always stored as RGB555; decode natively and convert refRgb16 when target is RGB565.
    if (!decode_sf2_frame_1x(
            sf2Buf, sf2Size, frameIdx, false,
            pic->width1x, pic->height1x,
            pic->refRgb16, pic->refOpaque, pic->refRgba1x)) {
        return nullptr;
    }
    if (isRgb565) {
        for (size_t i = 0; i < pic->refRgb16.size(); ++i) {
            if (pic->refOpaque[i] != 0u) {
                pic->refRgb16[i] = rgb555_to_rgb565(pic->refRgb16[i]);
            }
        }
    }
    if (pic->width1x * 4 != pic->width4x || pic->height1x * 4 != pic->height4x) {
        return nullptr;
    }
    return pic;
}

bool evaluate_quad_visibility_and_fade(
    HdQuadDraw& quad,
    const uint8_t* fb16Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    bool topDown) {
    if (!quad.pic || !fb16Bytes || fbW <= 0 || fbH <= 0 || fbStrideBytes < fbW * 2) return false;
    if (quad.srcX < 0 || quad.srcY < 0) return false;
    const auto& p = *quad.pic;
    if (p.width1x <= 0 || p.height1x <= 0) return false;
    const size_t expectedRefPx = static_cast<size_t>(p.width1x) * static_cast<size_t>(p.height1x);
    if (p.refOpaque.size() < expectedRefPx || p.refRgb16.size() < expectedRefPx) return false;

    const int effW = (quad.clipW > 0) ? std::min(quad.clipW, p.width1x - quad.srcX) : (p.width1x - quad.srcX);
    const int effH = (quad.clipH > 0) ? std::min(quad.clipH, p.height1x - quad.srcY) : (p.height1x - quad.srcY);
    if (effW <= 0 || effH <= 0) return false;

    const int x0 = std::max(0, quad.dstX);
    const int y0 = std::max(0, quad.dstY);
    const int x1 = std::min(fbW, quad.dstX + effW);
    const int y1 = std::min(fbH, quad.dstY + effH);
    if (x0 >= x1 || y0 >= y1) return false;

    const bool isRgb565 = (fmt == SurfacePixelFormat::Rgb565);
    const int spanW = x1 - x0;
    const int spanH = y1 - y0;
    const int stepX = std::max(1, spanW / 18);
    const int stepY = std::max(1, spanH / 14);

    struct SamplePair {
        uint8_t fbR, fbG, fbB;
        uint8_t refR, refG, refB;
        bool exact;
    };
    std::vector<SamplePair> samples;
    samples.reserve(256);

    int exactCount = 0;
    int brightSamples = 0;
    for (int ly = y0; ly < y1; ly += stepY) {
        const int srcRow = topDown ? ly : (fbH - 1 - ly);
        const uint8_t* fbRow = fb16Bytes + static_cast<size_t>(srcRow) * static_cast<size_t>(fbStrideBytes);
        const int sy = quad.srcY + (ly - quad.dstY);
        for (int lx = x0; lx < x1; lx += stepX) {
            const int localX = quad.srcX + (lx - quad.dstX);
            const int sx = quad.flipX ? (p.width1x - 1 - localX) : localX;
            if (sx < 0 || sx >= p.width1x) continue;
            const size_t ridx = static_cast<size_t>(sy) * static_cast<size_t>(p.width1x) + static_cast<size_t>(sx);
            if (!p.refOpaque[ridx]) continue;

            uint16_t fbPx = 0;
            std::memcpy(&fbPx, fbRow + static_cast<size_t>(lx) * 2u, 2u);
            uint16_t refPx = p.refRgb16[ridx];
            if (!isRgb565) {
                fbPx &= 0x7FFFu;
                refPx &= 0x7FFFu;
            }

            const bool isExact = (fbPx == refPx);
            if (isExact) ++exactCount;

            uint8_t fr = 0, fg = 0, fb = 0, rr = 0, rg = 0, rb = 0;
            if (isRgb565) {
                fr = static_cast<uint8_t>((fbPx >> 11) & 0x1Fu);
                fg = static_cast<uint8_t>((fbPx >> 6) & 0x1Fu);
                fb = static_cast<uint8_t>(fbPx & 0x1Fu);
                rr = static_cast<uint8_t>((refPx >> 11) & 0x1Fu);
                rg = static_cast<uint8_t>((refPx >> 6) & 0x1Fu);
                rb = static_cast<uint8_t>(refPx & 0x1Fu);
            } else {
                fr = static_cast<uint8_t>((fbPx >> 10) & 0x1Fu);
                fg = static_cast<uint8_t>((fbPx >> 5) & 0x1Fu);
                fb = static_cast<uint8_t>(fbPx & 0x1Fu);
                rr = static_cast<uint8_t>((refPx >> 10) & 0x1Fu);
                rg = static_cast<uint8_t>((refPx >> 5) & 0x1Fu);
                rb = static_cast<uint8_t>(refPx & 0x1Fu);
            }

            if (std::max({rr, rg, rb}) >= 6u) {
                ++brightSamples;
                samples.push_back({fr, fg, fb, rr, rg, rb, isExact});
            }
        }
    }

    if (samples.empty()) {
        if (exactCount > 0) {
            quad.fadeScale = 1.0f;
            quad.exactOnly = true;
            return true;
        }
        return false;
    }

    int brightExact = 0;
    int nonZeroFb = 0;
    for (const auto& s : samples) {
        if (s.exact) ++brightExact;
        if (s.fbR > 0u || s.fbG > 0u || s.fbB > 0u) ++nonZeroFb;
    }
    if (brightExact * 100 >= brightSamples * 12) {
        quad.fadeScale = 1.0f;
        quad.exactOnly = true;
        return true;
    }

    if (nonZeroFb * 100 < brightSamples * 20) {
        return false;
    }

    int bestW = 0;
    int bestMatches = 0;
    int bestNonZeroMatches = 0;
    for (int w = 2; w <= 31; ++w) {
        int matches = 0;
        int nonZeroMatches = 0;
        for (const auto& s : samples) {
            const int er = (static_cast<int>(s.refR) * w + 16) / 32;
            const int eg = (static_cast<int>(s.refG) * w + 16) / 32;
            const int eb = (static_cast<int>(s.refB) * w + 16) / 32;
            if (std::abs(static_cast<int>(s.fbR) - er) <= 1 &&
                std::abs(static_cast<int>(s.fbG) - eg) <= 1 &&
                std::abs(static_cast<int>(s.fbB) - eb) <= 1) {
                ++matches;
                if (s.fbR > 0u || s.fbG > 0u || s.fbB > 0u) {
                    ++nonZeroMatches;
                }
            }
        }
        if (matches > bestMatches) {
            bestMatches = matches;
            bestNonZeroMatches = nonZeroMatches;
            bestW = w;
        }
    }

    if (bestW > 0 &&
        bestMatches * 100 >= brightSamples * 35 &&
        bestNonZeroMatches * 100 >= brightSamples * 25) {
        quad.fadeScale = static_cast<float>(bestW) / 32.0f;
        quad.exactOnly = false;
        return true;
    }
    return false;
}

bool resolve_jpg_backdrop_asset(
    const BucketBManifest& manifest,
    const std::string& filename,
    const std::string& activeMapDatStem,
    const uint16_t* pixels,
    int width,
    int height,
    SurfacePixelFormat fmt,
    uint32_t& outAssetId) {
    outAssetId = 0;
    if (filename.empty() || width <= 0 || height <= 0) return false;
    const auto it = manifest.jpgByKey.find(JpgBackdropKey{basename_lower(filename), width, height});
    if (it == manifest.jpgByKey.end() || it->second.empty()) return false;

    const auto& cands = it->second;
    if (cands.size() == 1u) {
        outAssetId = cands[0];
        return true;
    }

    const uint32_t firstCrc = manifest.jpgEntries[cands[0]].jpgCrc32;
    bool allSameCrc = (firstCrc != 0u);
    uint32_t generatedPick = cands[0];
    for (uint32_t cid : cands) {
        const auto& e = manifest.jpgEntries[cid];
        if (e.jpgCrc32 != firstCrc) allSameCrc = false;
        if (e.generated && !manifest.jpgEntries[generatedPick].generated) generatedPick = cid;
    }
    if (allSameCrc) {
        outAssetId = generatedPick;
        return true;
    }

    auto match_by_stem = [&](const std::string& stem) -> bool {
        if (stem.empty()) return false;
        int hits = 0;
        uint32_t matched = 0;
        for (uint32_t cid : cands) {
            if (manifest.jpgEntries[cid].containerStemLower == stem) {
                matched = cid;
                ++hits;
            }
        }
        if (hits == 1) {
            outAssetId = matched;
            return true;
        }
        return false;
    };

    const std::string parentDir = parent_dir_name_lower(filename);
    if (match_by_stem(parentDir) || match_by_stem(activeMapDatStem)) {
        return true;
    }

    uint8_t sig[48] = {};
    if (pixels && compute_pixels_thumb_rgb(pixels, width, height, fmt == SurfacePixelFormat::Rgb565, sig)) {
        uint64_t bestDist = UINT64_MAX;
        uint64_t secondDist = UINT64_MAX;
        uint32_t bestCid = 0;
        bool anyThumb = false;
        for (uint32_t cid : cands) {
            const auto& e = manifest.jpgEntries[cid];
            if (!e.hasThumbRgb) continue;
            anyThumb = true;
            uint64_t dist = 0;
            for (size_t i = 0; i < 48u; ++i) {
                dist += static_cast<uint64_t>(std::abs(static_cast<int>(sig[i]) - static_cast<int>(e.thumbRgb[i])));
            }
            if (dist < bestDist) {
                secondDist = bestDist;
                bestDist = dist;
                bestCid = cid;
            } else if (dist < secondDist) {
                secondDist = dist;
            }
        }
        if (anyThumb && bestDist <= 48u * 12u && bestDist < secondDist) {
            outAssetId = bestCid;
            return true;
        }
    }

    return false;
}

bool init_hsj_hd2d_pack(const std::string& gameRootDir, std::string* outReason) {
    const std::string manifestPath = join_windows_path(gameRootDir, "hd\\bucket_b_manifest.json");
    BucketBManifest loaded;
    if (!load_bucket_b_manifest_file(manifestPath, loaded, outReason)) {
        return false;
    }
    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_hdGameRoot = gameRootDir;
    g_manifest = std::move(loaded);
    g_pendingQuads.clear();
    g_lastCommittedQuads.clear();
    g_activeMapDatStem.clear();
    g_lastFbChecksum = 0;
    g_hdReady.store(true, std::memory_order_release);
    return true;
}

bool is_hsj_hd2d_ready() {
    return g_hdReady.load(std::memory_order_acquire);
}

void notify_hsj_map_dat_opened(const char* path) {
    if (!path || !*path) return;
    std::string norm = lower_ascii(path);
    for (char& c : norm) {
        if (c == '\\') c = '/';
    }
    if (norm.size() < 9u || norm.compare(norm.size() - 4u, 4u, ".dat") != 0) return;
    if (norm.find("/map/") == std::string::npos) return;
    const std::string stem = stem_lower(norm);
    if (stem.empty()) return;
    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_activeMapDatStem = stem;
}

void submit_pending_hd_quad(HdQuadDraw quad) {
    if (!quad.pic) return;
    std::lock_guard<std::mutex> lk(g_hdMutex);
    if (g_pendingQuads.size() < 64u) {
        g_pendingQuads.push_back(std::move(quad));
    }
}

void consume_active_hd_quads(
    const uint8_t* fb16Bytes,
    int fbStrideBytes,
    int fbW,
    int fbH,
    SurfacePixelFormat fmt,
    std::vector<HdQuadDraw>& outQuads) {
    outQuads.clear();
    if (!fb16Bytes || fbW <= 0 || fbH <= 0) return;

    uint32_t fbSum = 0x811C9DC5u;
    fbSum = (fbSum ^ static_cast<uint32_t>(fbW)) * 0x01000193u;
    fbSum = (fbSum ^ static_cast<uint32_t>(fbH)) * 0x01000193u;
    fbSum = (fbSum ^ static_cast<uint32_t>(fmt)) * 0x01000193u;
    const int rowStep = std::max(1, fbH / 24);
    const size_t rowBytes = static_cast<size_t>(fbW) * 2u;
    for (int y = 0; y < fbH; y += rowStep) {
        const uint8_t* row = fb16Bytes + static_cast<size_t>(y) * static_cast<size_t>(fbStrideBytes);
        for (size_t x = 0; x + 4u <= rowBytes; x += 16u) {
            uint32_t v = 0;
            std::memcpy(&v, row + x, 4u);
            fbSum = (fbSum ^ v) * 0x01000193u;
        }
    }

    std::lock_guard<std::mutex> lk(g_hdMutex);
    if (g_pendingQuads.empty()) {
        if (!g_lastCommittedQuads.empty()) {
            if (fbSum == g_lastFbChecksum) {
                outQuads = g_lastCommittedQuads;
            } else {
                std::vector<HdQuadDraw> surviving;
                surviving.reserve(g_lastCommittedQuads.size());
                for (HdQuadDraw q : g_lastCommittedQuads) {
                    if (evaluate_quad_visibility_and_fade(q, fb16Bytes, fbStrideBytes, fbW, fbH, fmt, true)) {
                        surviving.push_back(std::move(q));
                    }
                }
                outQuads = surviving;
                g_lastCommittedQuads = std::move(surviving);
                g_lastFbChecksum = fbSum;
            }
        } else {
            g_lastFbChecksum = fbSum;
        }
        return;
    }

    std::vector<HdQuadDraw> pending;
    pending.swap(g_pendingQuads);
    for (auto& q : pending) {
        if (evaluate_quad_visibility_and_fade(q, fb16Bytes, fbStrideBytes, fbW, fbH, fmt, true)) {
            outQuads.push_back(std::move(q));
        }
    }
    if (!outQuads.empty()) {
        g_statQuadsEmitted.fetch_add(static_cast<uint64_t>(outQuads.size()), std::memory_order_relaxed);
    }
    g_lastCommittedQuads = outQuads;
    g_lastFbChecksum = fbSum;
}

void clear_active_hd_quads() {
    std::lock_guard<std::mutex> lk(g_hdMutex);
    g_pendingQuads.clear();
    g_lastCommittedQuads.clear();
    g_lastFbChecksum = 0u;
}

Hd2dStats get_hd2d_stats() {
    std::lock_guard<std::mutex> lk(g_hdMutex);
    Hd2dStats s{};
    s.sf2EntriesLoaded = g_manifest.sf2Entries.size();
    s.jpgEntriesLoaded = g_manifest.jpgEntries.size();
    s.quadsEmitted = g_statQuadsEmitted.load(std::memory_order_relaxed);
    return s;
}

} // namespace hsj

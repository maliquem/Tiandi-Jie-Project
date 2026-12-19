#include "vfs.h"

#include "../pixel_math.h"
#include "../runtime_util.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace hsj {
namespace {

constexpr size_t kVfsHeaderSize = 49u; // 0x31
constexpr size_t kVfsRecordSize = 39u; // 0x27

std::string norm_fwd_lower(const std::string& s) {
    std::string out = lower_ascii(s);
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    while (!out.empty() && out.front() == '/') out.erase(out.begin());
    return out;
}

std::string strip_multimedia_prefix(std::string norm) {
    while (norm.rfind("../", 0) == 0 || norm.rfind("./", 0) == 0) {
        if (norm.rfind("../", 0) == 0) norm.erase(0, 3);
        else norm.erase(0, 2);
    }
    if (norm.rfind("en/multimedia/", 0) == 0) {
        norm.erase(0, 14);
    } else if (norm.rfind("multimedia/", 0) == 0) {
        norm.erase(0, 11);
    }
    return norm;
}

std::string join_win(const std::string& base, const std::string& rel) {
    std::string out = base;
    while (!out.empty() && (out.back() == '\\' || out.back() == '/')) out.pop_back();
    if (!rel.empty()) {
        out.push_back('\\');
        for (char c : rel) {
            out.push_back((c == '/') ? '\\' : c);
        }
    }
    return out;
}

bool read_disk_bytes(const std::string& diskPath, std::vector<uint8_t>& out) {
    out.clear();
    std::ifstream ifs(utf8_to_wstring(diskPath).c_str(), std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const std::streamoff sz = ifs.tellg();
    if (sz < 0) return false;
    out.resize(static_cast<size_t>(sz));
    if (sz == 0) return true;
    ifs.seekg(0, std::ios::beg);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out.data()), sz));
}

bool file_exists_win(const std::string& diskPath) {
    const DWORD attrs = GetFileAttributesW(utf8_to_wstring(diskPath).c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

struct RawTocRec {
    uint16_t isDir = 0;
    uint32_t sizeOrCount = 0;
    std::string name;
    uint32_t offset = 0;
};

bool walk_toc(
    const std::vector<RawTocRec>& recs,
    size_t& cur,
    uint32_t count,
    const std::string& prefix,
    uint64_t dataStart,
    uint64_t fileSize,
    DatArchiveIndex& outIndex) {
    for (uint32_t i = 0; i < count; ++i) {
        if (cur >= recs.size()) return false;
        const RawTocRec& r = recs[cur++];
        const std::string rel = prefix.empty() ? r.name : (prefix + "/" + r.name);
        if (r.isDir != 0u) {
            if (!walk_toc(recs, cur, r.sizeOrCount, rel, dataStart, fileSize, outIndex)) {
                return false;
            }
        } else {
            if (static_cast<uint64_t>(r.offset) < dataStart ||
                !range_within(r.offset, r.sizeOrCount, static_cast<size_t>(fileSize))) {
                return false;
            }
            const size_t idx = outIndex.entries.size();
            outIndex.entries.push_back(DatEntrySpan{rel, r.offset, r.sizeOrCount});
            const std::string relLow = norm_fwd_lower(rel);
            outIndex.byRelLower.emplace(relLow, idx);
            const size_t slash = relLow.find_last_of('/');
            const std::string baseLow = (slash == std::string::npos) ? relLow : relLow.substr(slash + 1u);
            outIndex.byBaseLower.emplace(baseLow, idx);
        }
    }
    return true;
}

} // namespace

bool Vfs::index_dat_file(const std::string& diskPath, const std::string& archiveRel, DatArchiveIndex& outIndex) {
    outIndex = DatArchiveIndex{};
    std::ifstream ifs(utf8_to_wstring(diskPath).c_str(), std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const std::streamoff sz = ifs.tellg();
    if (sz < static_cast<std::streamoff>(kVfsHeaderSize)) return false;

    uint8_t hdr[kVfsHeaderSize] = {};
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(hdr), kVfsHeaderSize)) return false;

    uint32_t ver = 0, tocEndQuirk = 0, topCount = 0, firstOff = 0;
    uint16_t flag1 = 0, flag2 = 0;
    std::memcpy(&ver, hdr + 0x00, 4u);
    std::memcpy(&flag1, hdr + 0x04, 2u);
    std::memcpy(&tocEndQuirk, hdr + 0x06, 4u);
    std::memcpy(&flag2, hdr + 0x0A, 2u);
    std::memcpy(&topCount, hdr + 0x0C, 4u);
    std::memcpy(&firstOff, hdr + 0x2D, 4u);
    if (ver != 1u || flag1 != 1u || flag2 != 1u || firstOff != kVfsHeaderSize) return false;
    if (tocEndQuirk < kVfsRecordSize || (tocEndQuirk - kVfsRecordSize) % kVfsRecordSize != 0u) return false;

    const size_t nRecs = (tocEndQuirk - kVfsRecordSize) / kVfsRecordSize;
    const uint64_t dataStart = kVfsHeaderSize + static_cast<uint64_t>(nRecs) * kVfsRecordSize;
    if (dataStart > static_cast<uint64_t>(sz)) return false;

    std::vector<uint8_t> tocBuf(nRecs * kVfsRecordSize);
    if (nRecs > 0u && !ifs.read(reinterpret_cast<char*>(tocBuf.data()), static_cast<std::streamsize>(tocBuf.size()))) {
        return false;
    }

    std::vector<RawTocRec> recs(nRecs);
    for (size_t i = 0; i < nRecs; ++i) {
        const uint8_t* rec = tocBuf.data() + i * kVfsRecordSize;
        std::memcpy(&recs[i].isDir, rec + 0x00, 2u);
        std::memcpy(&recs[i].sizeOrCount, rec + 0x02, 4u);
        std::memcpy(&recs[i].offset, rec + 0x23, 4u);
        char nameBuf[26] = {};
        std::memcpy(nameBuf, rec + 0x0A, 25u);
        recs[i].name = wide_to_utf8(big5_to_utf16(nameBuf));
    }

    outIndex.diskPath = diskPath;
    outIndex.archiveRel = archiveRel;
    outIndex.fileSize = static_cast<uint64_t>(sz);
    size_t cur = 0;
    if (!walk_toc(recs, cur, topCount, "", dataStart, static_cast<uint64_t>(sz), outIndex)) {
        return false;
    }
    return cur == nRecs;
}

bool Vfs::mount(const std::string& gameRootDir, const std::string& language) {
    m_gameRoot = gameRootDir;
    while (!m_gameRoot.empty() && (m_gameRoot.back() == '\\' || m_gameRoot.back() == '/')) {
        m_gameRoot.pop_back();
    }
    set_language(language);
    {
        std::lock_guard<std::mutex> lk(m_cacheMutex);
        m_archives.clear();
    }

    m_coreArchiveRels = {
        "Sys/Sys.DAT",
        "menusdir.DAT",
        "Map/Dat/Dat.dat",
        "Music/Music.DAT",
    };

    const std::string sysDat = join_win(m_gameRoot, "Multimedia\\Sys\\Sys.DAT");
    m_mounted = file_exists_win(sysDat);
    if (m_mounted) {
        for (const auto& rel : m_coreArchiveRels) {
            get_or_load_archive("Multimedia/" + rel);
            if (m_language == "en") {
                get_or_load_archive("en/Multimedia/" + rel);
            }
        }
    }
    return m_mounted;
}

void Vfs::set_language(const std::string& language) {
    const std::string l = lower_ascii(language);
    m_language = (l == "zh") ? "zh" : "en";
}

const DatArchiveIndex* Vfs::get_or_load_archive(const std::string& relFromGameRoot) const {
    const std::string key = norm_fwd_lower(relFromGameRoot);
    std::lock_guard<std::mutex> lk(m_cacheMutex);
    auto it = m_archives.find(key);
    if (it != m_archives.end()) {
        return &it->second;
    }
    const std::string diskPath = join_win(m_gameRoot, key);
    if (!file_exists_win(diskPath)) {
        return nullptr;
    }
    DatArchiveIndex parsed;
    if (!index_dat_file(diskPath, key, parsed)) {
        return nullptr;
    }
    auto [ins, _] = m_archives.emplace(key, std::move(parsed));
    return &ins->second;
}

bool Vfs::read_from_indexed_archive(
    const DatArchiveIndex& idx,
    const std::string& entryPath,
    std::vector<uint8_t>& outBytes) const {
    outBytes.clear();
    const std::string q = norm_fwd_lower(entryPath);
    auto it = idx.byRelLower.find(q);
    if (it == idx.byRelLower.end()) {
        const size_t slash = q.find_last_of('/');
        const std::string base = (slash == std::string::npos) ? q : q.substr(slash + 1u);
        it = idx.byBaseLower.find(base);
        if (it == idx.byBaseLower.end()) return false;
    }
    const DatEntrySpan& span = idx.entries[it->second];
    std::ifstream ifs(utf8_to_wstring(idx.diskPath).c_str(), std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(static_cast<std::streamoff>(span.offset), std::ios::beg);
    outBytes.resize(span.size);
    if (span.size == 0u) return true;
    if (!ifs.read(reinterpret_cast<char*>(outBytes.data()), span.size)) {
        outBytes.clear();
        return false;
    }
    return true;
}

bool Vfs::read_archive_entry(
    const std::string& datRelFromMultimedia,
    const std::string& entryPath,
    std::vector<uint8_t>& outBytes,
    std::string* outOriginContainer) const {
    outBytes.clear();
    if (m_gameRoot.empty()) return false;
    std::string datNorm = strip_multimedia_prefix(norm_fwd_lower(datRelFromMultimedia));
    if (datNorm.find('/') == std::string::npos) {
        for (const auto& core : m_coreArchiveRels) {
            const std::string coreLow = norm_fwd_lower(core);
            const size_t sl = coreLow.find_last_of('/');
            const std::string coreBase = (sl == std::string::npos) ? coreLow : coreLow.substr(sl + 1u);
            if (coreBase == datNorm) {
                datNorm = coreLow;
                break;
            }
        }
    }
    if (m_language == "en" && !is_non_overlay_filename(datNorm)) {
        if (const DatArchiveIndex* enIdx = get_or_load_archive("en/Multimedia/" + datNorm)) {
            if (read_from_indexed_archive(*enIdx, entryPath, outBytes)) {
                if (outOriginContainer) *outOriginContainer = enIdx->archiveRel;
                return true;
            }
        }
    }
    if (const DatArchiveIndex* baseIdx = get_or_load_archive("Multimedia/" + datNorm)) {
        if (read_from_indexed_archive(*baseIdx, entryPath, outBytes)) {
            if (outOriginContainer) *outOriginContainer = baseIdx->archiveRel;
            return true;
        }
    }
    return false;
}

bool Vfs::read_file(
    const std::string& relPath,
    std::vector<uint8_t>& outBytes,
    const std::string& hintDatRel,
    std::string* outOrigin) const {
    outBytes.clear();
    if (m_gameRoot.empty() || relPath.empty()) return false;

    // Support "Archive.DAT::EntryPath" shorthand directly.
    const size_t sep = relPath.find("::");
    if (sep != std::string::npos) {
        return read_archive_entry(relPath.substr(0, sep), relPath.substr(sep + 2u), outBytes, outOrigin);
    }

    const std::string norm = strip_multimedia_prefix(norm_fwd_lower(relPath));
    const bool allowOverlay = (m_language == "en") && !is_non_overlay_filename(norm);

    // 1. Loose en/Multimedia/...
    if (allowOverlay) {
        const std::string p = join_win(m_gameRoot, "en/Multimedia/" + norm);
        if (file_exists_win(p) && read_disk_bytes(p, outBytes)) {
            if (outOrigin) *outOrigin = "en/Multimedia/" + norm;
            return true;
        }
    }

    // 2. Loose Multimedia/...
    {
        const std::string p = join_win(m_gameRoot, "Multimedia/" + norm);
        if (file_exists_win(p) && read_disk_bytes(p, outBytes)) {
            if (outOrigin) *outOrigin = "Multimedia/" + norm;
            return true;
        }
    }

    // 3. Explicit .DAT hint (en/ overlay first, then base)
    if (!hintDatRel.empty()) {
        if (read_archive_entry(hintDatRel, norm, outBytes, outOrigin)) {
            return true;
        }
    }

    // 4. Fallback across core archives (en/ overlay first, then base)
    for (const auto& datRel : m_coreArchiveRels) {
        if (read_archive_entry(datRel, norm, outBytes, outOrigin)) {
            return true;
        }
    }
    return false;
}

std::string Vfs::resolve_disk_path(const std::string& relFromMultimedia) const {
    if (m_gameRoot.empty() || relFromMultimedia.empty()) return {};
    const std::string norm = strip_multimedia_prefix(norm_fwd_lower(relFromMultimedia));
    if (m_language == "en" && !is_non_overlay_filename(norm)) {
        const std::string pEn = join_win(m_gameRoot, "en/Multimedia/" + norm);
        if (file_exists_win(pEn)) return pEn;
    }
    const std::string pBase = join_win(m_gameRoot, "Multimedia/" + norm);
    if (file_exists_win(pBase)) return pBase;
    return {};
}

bool Vfs::read_root_file(const std::string& relFromRoot, std::vector<uint8_t>& outBytes) const {
    outBytes.clear();
    if (m_gameRoot.empty() || relFromRoot.empty()) return false;
    const std::string diskPath = join_win(m_gameRoot, norm_fwd_lower(relFromRoot));
    return read_disk_bytes(diskPath, outBytes);
}

} // namespace hsj

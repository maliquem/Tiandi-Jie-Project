#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace hsj {

struct DatEntrySpan {
    std::string relPath;
    uint32_t offset = 0;
    uint32_t size = 0;
};

struct DatArchiveIndex {
    std::string diskPath;
    std::string archiveRel;
    uint64_t fileSize = 0;
    std::vector<DatEntrySpan> entries;
    std::unordered_map<std::string, size_t> byRelLower;
    std::unordered_map<std::string, size_t> byBaseLower;
};

// Unified case-insensitive VFS for hsj assets:
// Precedence: en/Multimedia/... (loose) -> Multimedia/... (loose)
//          -> en/Multimedia/*.DAT entry -> Multimedia/*.DAT entry.
class Vfs {
public:
    bool mount(const std::string& gameRootDir, const std::string& language = "en");
    void set_language(const std::string& language);

    const std::string& game_root() const { return m_gameRoot; }
    const std::string& language() const { return m_language; }
    bool is_mounted() const { return m_mounted; }

    // Reads a logical asset path under Multimedia/ (e.g. "menus/men_9300.SF2" or "Sys.DAT::NAMELIST.LIS").
    bool read_file(
        const std::string& relPath,
        std::vector<uint8_t>& outBytes,
        const std::string& hintDatRel = "",
        std::string* outOrigin = nullptr) const;

    // Reads an entry directly from a specific .DAT container under Multimedia/ (respecting en/ overlay first).
    bool read_archive_entry(
        const std::string& datRelFromMultimedia,
        const std::string& entryPath,
        std::vector<uint8_t>& outBytes,
        std::string* outOriginContainer = nullptr) const;

    // Resolves a loose asset under Multimedia/ to an on-disk path (e.g. Mov/1.dat for Bink).
    std::string resolve_disk_path(const std::string& relFromMultimedia) const;

    // Reads a file relative to <gameRoot> (e.g. "en/hsj_fmv_subtitles.json", "Multimedia/Save/NewGame.TSF").
    bool read_root_file(const std::string& relFromRoot, std::vector<uint8_t>& outBytes) const;

    // Parses a 0x31-byte header + 39-byte TOC Han-Tang .DAT file into an index (without loading payloads).
    static bool index_dat_file(const std::string& diskPath, const std::string& archiveRel, DatArchiveIndex& outIndex);

private:
    const DatArchiveIndex* get_or_load_archive(const std::string& relFromGameRoot) const;
    bool read_from_indexed_archive(
        const DatArchiveIndex& idx,
        const std::string& entryPath,
        std::vector<uint8_t>& outBytes) const;

    std::string m_gameRoot;
    std::string m_language = "en";
    bool m_mounted = false;

    mutable std::mutex m_cacheMutex;
    mutable std::unordered_map<std::string, DatArchiveIndex> m_archives;
    std::vector<std::string> m_coreArchiveRels;
};

} // namespace hsj

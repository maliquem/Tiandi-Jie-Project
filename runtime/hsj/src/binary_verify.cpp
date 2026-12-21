#include "binary_verify.h"

#include "runtime_util.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace hsj {
namespace {

std::string basename_lower_ascii(const std::string& pathOrName) {
    const size_t slash = pathOrName.find_last_of("\\/");
    const std::string base = (slash == std::string::npos) ? pathOrName : pathOrName.substr(slash + 1u);
    return lower_ascii(base);
}

std::string section_name_str(const IMAGE_SECTION_HEADER& sec) {
    char buf[9] = {};
    std::memcpy(buf, sec.Name, 8u);
    return std::string(buf);
}

bool read_bounded_cstr(const uint8_t* base, size_t maxBytes, size_t off, std::string& out) {
    out.clear();
    if (!base || off >= maxBytes) return false;
    const size_t limit = std::min<size_t>(maxBytes - off, 128u);
    for (size_t i = 0; i < limit; ++i) {
        const char c = static_cast<char>(base[off + i]);
        if (c == '\0') return !out.empty();
        out.push_back(c);
    }
    return false;
}

} // namespace

double compute_shannon_entropy(const uint8_t* data, size_t len) {
    if (!data || len == 0u) return 0.0;
    std::array<uint64_t, 256> hist{};
    for (size_t i = 0; i < len; ++i) {
        ++hist[data[i]];
    }
    const double invN = 1.0 / static_cast<double>(len);
    double entropy = 0.0;
    for (uint64_t count : hist) {
        if (count == 0u) continue;
        const double p = static_cast<double>(count) * invN;
        entropy -= p * std::log2(p);
    }
    return entropy;
}

namespace {

bool safe_compute_shannon_entropy(const uint8_t* data, size_t len, double& outEntropy) {
    outEntropy = 0.0;
    if (!data || len == 0u) return false;
    uint64_t hist[256] = {};
#if defined(_MSC_VER)
    const bool ok = run_seh([&]() {
        for (size_t i = 0; i < len; ++i) {
            ++hist[data[i]];
        }
    });
    if (!ok) {
        return false;
    }
#else
    if (!is_readable_memory_range(data, len)) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        ++hist[data[i]];
    }
#endif
    const double invN = 1.0 / static_cast<double>(len);
    double entropy = 0.0;
    for (uint64_t count : hist) {
        if (count == 0u) continue;
        const double p = static_cast<double>(count) * invN;
        entropy -= p * std::log2(p);
    }
    outEntropy = entropy;
    return true;
}

} // namespace

HsjBinaryReport inspect_hsj_pe32_buffer(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    const std::string& exeFileName) {
    HsjBinaryReport report{};

    if (!exeFileName.empty()) {
        const std::string base = basename_lower_ascii(exeFileName);
        if (base != "rpg.exe" && base != "rpg_clean.exe") {
            report.status = HsjBinaryStatus::NotHsjProcess;
            report.summary = "Non-hsj process (" + base + "); delegating to system ddraw.dll";
            return report;
        }
    }

    const IMAGE_NT_HEADERS32* nt = nullptr;
    std::string peErr;
    if (!validate_pe32_header(imageBase, imageSize, nt, &peErr)) {
        report.status = HsjBinaryStatus::NotHsjProcess;
        report.summary = "Invalid PE32 image: " + peErr;
        return report;
    }

    const uint32_t entryRva = nt->OptionalHeader.AddressOfEntryPoint;
    const WORD numSections = nt->FileHeader.NumberOfSections;
    const auto* firstSec = IMAGE_FIRST_SECTION(nt);
    const size_t secTableOff = static_cast<size_t>(reinterpret_cast<const uint8_t*>(firstSec) - imageBase);
    if (!range_within(secTableOff, static_cast<uint64_t>(numSections) * sizeof(IMAGE_SECTION_HEADER), imageSize)) {
        report.status = HsjBinaryStatus::NotHsjProcess;
        report.summary = "Truncated PE32 section table";
        return report;
    }

    constexpr double kEncryptedEntropyThreshold = 7.2;
    bool hasDecryptedSforceCode = false;

    for (WORD i = 0; i < numSections; ++i) {
        const IMAGE_SECTION_HEADER& sec = firstSec[i];
        const std::string name = section_name_str(sec);
        const std::string nameLow = lower_ascii(name);

        const uint32_t secSpan = std::max(sec.Misc.VirtualSize, sec.SizeOfRawData);
        if (entryRva >= sec.VirtualAddress && entryRva < sec.VirtualAddress + secSpan) {
            report.entrySectionName = name;
        }

        const size_t dataOff = isDiskLayout ? static_cast<size_t>(sec.PointerToRawData)
                                            : static_cast<size_t>(sec.VirtualAddress);
        const size_t rawLen = isDiskLayout
                                  ? static_cast<size_t>(sec.SizeOfRawData)
                                  : static_cast<size_t>(
                                        sec.Misc.VirtualSize > 0u
                                            ? (sec.SizeOfRawData > 0u
                                                   ? std::min(sec.Misc.VirtualSize, sec.SizeOfRawData)
                                                   : sec.Misc.VirtualSize)
                                            : sec.SizeOfRawData);
        const size_t availLen = (dataOff < imageSize) ? std::min(rawLen, imageSize - dataOff) : 0u;
        const bool isExecOrCode =
            (sec.Characteristics & (IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE)) != 0u;

        if (nameLow.rfind(".sforce", 0) == 0) {
            report.hasSforceSection = true;
            double ent = 0.0;
            if (availLen > 0u && safe_compute_shannon_entropy(imageBase + dataOff, availLen, ent)) {
                if (ent > report.maxSforceEntropy) {
                    report.maxSforceEntropy = ent;
                }
                if (isExecOrCode && ent < kEncryptedEntropyThreshold) {
                    hasDecryptedSforceCode = true;
                }
            }
        } else if (availLen > 0u && nameLow != ".start" && (nameLow == ".text" || isExecOrCode)) {
            double codeEnt = 0.0;
            if (safe_compute_shannon_entropy(imageBase + dataOff, availLen, codeEnt) &&
                codeEnt < kEncryptedEntropyThreshold) {
                report.hasDecryptedTextSection = true;
            }
        }
    }

    // Scan Import Directory for StarForce anchors (protect.dll / Rpg.mdb / ExeRPG.MDB).
    const auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (impDir.VirtualAddress != 0u) {
        size_t impOff = 0;
        if (map_rva_to_offset(nt, imageSize, impDir.VirtualAddress, sizeof(IMAGE_IMPORT_DESCRIPTOR), isDiskLayout, impOff)) {
            for (size_t idx = 0; idx < 256u; ++idx) {
                const size_t descOff = impOff + idx * sizeof(IMAGE_IMPORT_DESCRIPTOR);
                if (!range_within(descOff, sizeof(IMAGE_IMPORT_DESCRIPTOR), imageSize)) break;
                IMAGE_IMPORT_DESCRIPTOR desc{};
                std::memcpy(&desc, imageBase + descOff, sizeof(desc));
                if (desc.Name == 0u && desc.FirstThunk == 0u) break;
                if (desc.Name == 0u) continue;
                size_t nameOff = 0;
                if (!map_rva_to_offset(nt, imageSize, desc.Name, 1u, isDiskLayout, nameOff)) continue;
                std::string dllName;
                if (!read_bounded_cstr(imageBase, imageSize, nameOff, dllName)) continue;
                const std::string dllLow = lower_ascii(dllName);
                if (dllLow == "protect.dll" || dllLow == "rpg.mdb" || dllLow == "exerpg.mdb") {
                    report.hasProtectOrMdbImport = true;
                    report.matchedImport = dllName;
                }
            }
        }
    }

    const bool hasEncryptedSforce =
        report.hasSforceSection &&
        (report.maxSforceEntropy >= kEncryptedEntropyThreshold ||
         (!hasDecryptedSforceCode && !report.hasDecryptedTextSection));

    if (hasEncryptedSforce || report.hasProtectOrMdbImport) {
        report.status = HsjBinaryStatus::StarForceEncrypted;
        char buf[512];
        std::snprintf(
            buf,
            sizeof(buf),
            "StarForce v3.03.017 encryption detected (.sforce=%d max_entropy=%.3f import='%s' ep_sec='%s'). "
            "Zero byte patches applied to encrypted sections. Place an unpacked v1.06E Rpg.exe or Rpg_clean.exe "
            "in Exe\\ to activate full Win11 D3D11/No-CD/overlay/FMV/HD hooks.",
            report.hasSforceSection ? 1 : 0,
            report.maxSforceEntropy,
            report.matchedImport.empty() ? "none" : report.matchedImport.c_str(),
            report.entrySectionName.empty() ? "?" : report.entrySectionName.c_str());
        report.summary = buf;
        return report;
    }

    if (hasDecryptedSforceCode) {
        report.hasDecryptedTextSection = true;
    }

    if (report.hasDecryptedTextSection) {
        report.status = HsjBinaryStatus::CleanUnpacked;
        report.summary = "Clean unpacked PE32 hsj binary verified (decrypted code section, no active StarForce); full hooks enabled.";
        return report;
    }

    report.status = HsjBinaryStatus::NotHsjProcess;
    report.summary = "PE32 image lacks decrypted .text section; delegating to system ddraw.dll.";
    return report;
}

HsjBinaryReport inspect_hsj_pe32_file(const std::wstring& exePath) {
    HsjBinaryReport report{};
    if (exePath.empty()) {
        report.summary = "Empty executable path";
        return report;
    }
    std::ifstream ifs(exePath.c_str(), std::ios::binary | std::ios::ate);
    if (!ifs) {
        report.summary = "Unable to open PE32 file for static inspection";
        return report;
    }
    const std::streamoff sz = ifs.tellg();
    if (sz <= 0 || sz > 64 * 1024 * 1024) {
        report.summary = "Invalid PE32 file size";
        return report;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) {
        report.summary = "Failed to read PE32 file bytes";
        return report;
    }
    return inspect_hsj_pe32_buffer(buf.data(), buf.size(), true, wide_to_utf8(exePath));
}

HsjBinaryReport inspect_current_hsj_module(HMODULE mainExe) {
    HsjBinaryReport report{};
    if (!mainExe) return report;

    char exePathA[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameA(mainExe, exePathA, static_cast<DWORD>(std::size(exePathA)));
    const std::string exePath = (len > 0u && len < std::size(exePathA)) ? std::string(exePathA, len) : std::string{};

    const auto* base = reinterpret_cast<const uint8_t*>(mainExe);
    const IMAGE_NT_HEADERS32* nt = nullptr;
    if (!validate_pe32_header(base, 0x1000u, nt, nullptr)) {
        report.status = HsjBinaryStatus::NotHsjProcess;
        report.summary = "Host process is not PE32 x86";
        return report;
    }
    const size_t imageSize = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    return inspect_hsj_pe32_buffer(base, imageSize, false, exePath);
}

const char* hsj_binary_status_name(HsjBinaryStatus status) {
    switch (status) {
        case HsjBinaryStatus::NotHsjProcess: return "NotHsjProcess";
        case HsjBinaryStatus::StarForceEncrypted: return "StarForceEncrypted";
        case HsjBinaryStatus::CleanUnpacked: return "CleanUnpacked";
    }
    return "Unknown";
}

} // namespace hsj

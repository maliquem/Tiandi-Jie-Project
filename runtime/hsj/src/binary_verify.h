#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace hsj {

enum class HsjBinaryStatus : int {
    NotHsjProcess = 0,
    StarForceEncrypted = 1,
    CleanUnpacked = 2,
};

struct HsjBinaryReport {
    HsjBinaryStatus status = HsjBinaryStatus::NotHsjProcess;
    bool hasSforceSection = false;
    bool hasProtectOrMdbImport = false;
    bool hasDecryptedTextSection = false;
    double maxSforceEntropy = 0.0;
    std::string matchedImport;
    std::string entrySectionName;
    std::string summary;
};

// Computes Shannon entropy in bits/byte [0.0, 8.0] over `data[0..len)`.
double compute_shannon_entropy(const uint8_t* data, size_t len);

// Inspects a PE32 x86 image buffer (either on-disk file layout or loaded memory layout) without executing it.
// If `exeFileName` is non-empty, verifies the basename matches Rpg.exe or Rpg_clean.exe (case-insensitive).
HsjBinaryReport inspect_hsj_pe32_buffer(
    const uint8_t* imageBase,
    size_t imageSize,
    bool isDiskLayout,
    const std::string& exeFileName = "");

// Statically reads and inspects a PE32 file on disk (never loads or executes it).
HsjBinaryReport inspect_hsj_pe32_file(const std::wstring& exePath);

// Inspects the currently running host process PE32 image and executable basename.
HsjBinaryReport inspect_current_hsj_module(HMODULE mainExe);

const char* hsj_binary_status_name(HsjBinaryStatus status);

} // namespace hsj

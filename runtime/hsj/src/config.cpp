#include "config.h"

#include "runtime_util.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace hsj {
namespace {

std::string trim(std::string s) {
    auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), is_space));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), is_space).base(), s.end());
    return s;
}

int parse_int_clamped(const std::string& v, int fallback, int lo, int hi) {
    char* end = nullptr;
    const long parsed = std::strtol(v.c_str(), &end, 10);
    if (end == v.c_str()) return fallback;
    return std::clamp(static_cast<int>(parsed), lo, hi);
}

float parse_float_clamped(const std::string& v, float fallback, float lo, float hi) {
    char* end = nullptr;
    const float parsed = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(parsed)) return fallback;
    return std::clamp(parsed, lo, hi);
}

std::string read_env_utf8(const wchar_t* name) {
    wchar_t envBuf[MAX_PATH * 2] = {};
    const DWORD envLen = GetEnvironmentVariableW(name, envBuf, static_cast<DWORD>(std::size(envBuf)));
    if (envLen > 0 && envLen < std::size(envBuf)) {
        return wide_to_utf8(std::wstring(envBuf, envLen));
    }
    return {};
}

int parse_tribool_flag_from_cmdline(const std::wstring& cmdLine, const std::wstring& flag) {
    int result = -1;
    size_t searchFrom = 0;
    while (searchFrom < cmdLine.size()) {
        const size_t pos = cmdLine.find(flag, searchFrom);
        if (pos == std::wstring::npos) break;
        const bool validLead = (pos == 0 || cmdLine[pos - 1] == L' ' || cmdLine[pos - 1] == L'\t');
        const size_t after = pos + flag.size();
        if (!validLead) {
            searchFrom = after;
            continue;
        }
        if (after == cmdLine.size() || cmdLine[after] == L' ' || cmdLine[after] == L'\t') {
            result = 1;
        } else if (cmdLine[after] == L'=' && after + 1 < cmdLine.size()) {
            const wchar_t c = cmdLine[after + 1];
            if (c == L'0' || c == L'f' || c == L'F' || c == L'n' || c == L'N') {
                result = 0;
            } else if (c == L'1' || c == L't' || c == L'T' || c == L'y' || c == L'Y') {
                result = 1;
            }
        }
        searchFrom = after;
    }
    return result;
}

std::string parse_string_flag_from_cmdline(const std::wstring& cmdLine, const std::wstring& flag) {
    std::string result;
    size_t searchFrom = 0;
    while (searchFrom < cmdLine.size()) {
        const size_t pos = cmdLine.find(flag, searchFrom);
        if (pos == std::wstring::npos) break;
        const bool quotedWhole = (pos > 0 && cmdLine[pos - 1] == L'"' &&
                                  (pos == 1 || cmdLine[pos - 2] == L' ' || cmdLine[pos - 2] == L'\t'));
        const bool validLead = (pos == 0 || cmdLine[pos - 1] == L' ' || cmdLine[pos - 1] == L'\t' || quotedWhole);
        const size_t after = pos + flag.size();
        const bool validSep = (after < cmdLine.size() &&
                               (cmdLine[after] == L' ' || cmdLine[after] == L'\t' || cmdLine[after] == L'='));
        if (!validLead || !validSep) {
            searchFrom = after;
            continue;
        }
        size_t valPos = after;
        if (cmdLine[valPos] == L'=') {
            ++valPos;
        } else {
            while (valPos < cmdLine.size() && (cmdLine[valPos] == L' ' || cmdLine[valPos] == L'\t')) {
                ++valPos;
            }
        }
        if (valPos >= cmdLine.size()) break;
        std::wstring val;
        size_t nextPos = cmdLine.size();
        if (quotedWhole) {
            const size_t end = cmdLine.find(L'"', valPos);
            val = (end == std::wstring::npos) ? cmdLine.substr(valPos) : cmdLine.substr(valPos, end - valPos);
            nextPos = (end == std::wstring::npos) ? cmdLine.size() : (end + 1);
        } else if (cmdLine[valPos] == L'"') {
            ++valPos;
            const size_t end = cmdLine.find(L'"', valPos);
            val = (end == std::wstring::npos) ? cmdLine.substr(valPos) : cmdLine.substr(valPos, end - valPos);
            nextPos = (end == std::wstring::npos) ? cmdLine.size() : (end + 1);
        } else {
            const size_t end = cmdLine.find_first_of(L" \t", valPos);
            val = (end == std::wstring::npos) ? cmdLine.substr(valPos) : cmdLine.substr(valPos, end - valPos);
            nextPos = (end == std::wstring::npos) ? cmdLine.size() : end;
        }
        result = wide_to_utf8(val);
        searchFrom = nextPos;
    }
    return result;
}

std::string normalize_lang(const std::string& raw, const std::string& fallback) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "en" || lv == "zh") return lv;
    return fallback;
}

CrtMode parse_crt_mode(const std::string& raw, CrtMode fallback) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "off" || lv == "0") return CrtMode::Off;
    if (lv == "aperture_grille" || lv == "1") return CrtMode::ApertureGrille;
    if (lv == "slot_mask" || lv == "2") return CrtMode::SlotMask;
    return fallback;
}

SurfacePixelFormat parse_pixel_format(const std::string& raw, SurfacePixelFormat fallback) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "rgb565" || lv == "565" || lv == "16") return SurfacePixelFormat::Rgb565;
    if (lv == "rgb555" || lv == "555" || lv == "15") return SurfacePixelFormat::Rgb555;
    return fallback;
}

} // namespace

RuntimeConfig parse_config_text(const std::string& iniText) {
    RuntimeConfig cfg;
    size_t startOff = 0;
    if (iniText.size() >= 3 &&
        static_cast<unsigned char>(iniText[0]) == 0xEFu &&
        static_cast<unsigned char>(iniText[1]) == 0xBBu &&
        static_cast<unsigned char>(iniText[2]) == 0xBFu) {
        startOff = 3;
    }
    std::istringstream iss(startOff ? iniText.substr(startOff) : iniText);
    std::string line;
    while (std::getline(iss, line)) {
        const size_t comment = line.find_first_of(";#");
        if (comment != std::string::npos) line.resize(comment);
        line = trim(line);
        if (line.empty() || line.front() == '[') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = lower_ascii(trim(line.substr(0, eq)));
        const std::string val = trim(line.substr(eq + 1));

        if (key == "window_width") {
            cfg.windowWidth = parse_int_clamped(val, cfg.windowWidth, 640, 7680);
        } else if (key == "window_height") {
            cfg.windowHeight = parse_int_clamped(val, cfg.windowHeight, 400, 4320);
        } else if (key == "fullscreen") {
            cfg.fullscreen = parse_int_clamped(val, 0, 0, 1) != 0;
        } else if (key == "vsync") {
            cfg.vsync = parse_int_clamped(val, 1, 0, 1) != 0;
        } else if (key == "target_present_hz") {
            cfg.targetPresentHz = parse_int_clamped(val, cfg.targetPresentHz, 20, 240);
        } else if (key == "pixel_format") {
            cfg.pixelFormat = parse_pixel_format(val, cfg.pixelFormat);
        } else if (key == "crt_mode") {
            cfg.crtMode = parse_crt_mode(val, cfg.crtMode);
        } else if (key == "scanline_strength") {
            cfg.scanlineStrength = parse_float_clamped(val, cfg.scanlineStrength, 0.0f, 1.0f);
        } else if (key == "mask_strength") {
            cfg.maskStrength = parse_float_clamped(val, cfg.maskStrength, 0.0f, 1.0f);
        } else if (key == "bloom_strength") {
            cfg.bloomStrength = parse_float_clamped(val, cfg.bloomStrength, 0.0f, 0.5f);
        } else if (key == "virtual_cd_drive" && !val.empty()) {
            const char drv = static_cast<char>(std::toupper(static_cast<unsigned char>(val[0])));
            if (drv >= 'A' && drv <= 'Z') cfg.virtualCdDrive = drv;
        } else if (key == "language" || key == "lang") {
            cfg.language = normalize_lang(val, cfg.language);
        } else if (key == "vwf") {
            cfg.vwf = parse_int_clamped(val, 1, 0, 1) != 0;
        } else if (key == "widescreen") {
            cfg.widescreen = parse_int_clamped(val, 1, 0, 1) != 0;
        } else if (key == "fmv_subtitles") {
            cfg.fmvSubtitles = parse_int_clamped(val, 1, 0, 1) != 0;
        } else if (key == "hd_2d" || key == "hd2d") {
            cfg.hd2d = parse_int_clamped(val, 1, 0, 1) != 0;
        } else if (key == "headless") {
            cfg.headless = parse_int_clamped(val, 0, 0, 1) != 0;
        } else if (key == "qa_dump_dir") {
            cfg.qaDumpDir = val;
        } else if (key == "qa_dump_every_n") {
            cfg.qaDumpEveryN = parse_int_clamped(val, cfg.qaDumpEveryN, 1, 10000);
        } else if (key == "qa_dump_max_frames") {
            cfg.qaDumpMaxFrames = parse_int_clamped(val, cfg.qaDumpMaxFrames, 1, 10000);
        } else if (key == "qa_exit_after_dumps") {
            cfg.qaExitAfterDumps = parse_int_clamped(val, cfg.qaExitAfterDumps, 0, 10000);
        } else if (key == "log_file") {
            cfg.logFile = val;
        }
    }
    return cfg;
}

RuntimeConfig load_runtime_config(const std::wstring& iniPath, const std::wstring& cmdLine) {
    RuntimeConfig cfg;
    std::ifstream ifs(iniPath.c_str(), std::ios::binary);
    if (ifs) {
        std::ostringstream oss;
        oss << ifs.rdbuf();
        cfg = parse_config_text(oss.str());
    }

    if (std::string v = read_env_utf8(L"QA_DUMP_DIR"); !v.empty()) cfg.qaDumpDir = v;
    if (std::string v = read_env_utf8(L"HSJ_QA_DUMP_DIR"); !v.empty()) cfg.qaDumpDir = v;
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-dump"); !v.empty()) cfg.qaDumpDir = v;

    if (std::string v = read_env_utf8(L"HSJ_HEADLESS"); !v.empty()) {
        cfg.headless = parse_int_clamped(v, cfg.headless ? 1 : 0, 0, 1) != 0;
    }
    if (const int hl = parse_tribool_flag_from_cmdline(cmdLine, L"--headless"); hl >= 0) {
        cfg.headless = (hl != 0);
    }
    if (const int hl = parse_tribool_flag_from_cmdline(cmdLine, L"--qa-headless"); hl >= 0) {
        cfg.headless = (hl != 0);
    }

    if (std::string v = read_env_utf8(L"HSJ_LANG"); !v.empty()) {
        cfg.language = normalize_lang(v, cfg.language);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--lang"); !v.empty()) {
        cfg.language = normalize_lang(v, cfg.language);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--language"); !v.empty()) {
        cfg.language = normalize_lang(v, cfg.language);
    }
    if (std::string v = read_env_utf8(L"HSJ_PIXEL_FORMAT"); !v.empty()) {
        cfg.pixelFormat = parse_pixel_format(v, cfg.pixelFormat);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--pixel-format"); !v.empty()) {
        cfg.pixelFormat = parse_pixel_format(v, cfg.pixelFormat);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--crt"); !v.empty()) {
        cfg.crtMode = parse_crt_mode(v, cfg.crtMode);
    }
    if (const int vwfFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--vwf"); vwfFlag >= 0) {
        cfg.vwf = (vwfFlag != 0);
    }
    if (std::string v = read_env_utf8(L"HSJ_WIDESCREEN"); !v.empty()) {
        cfg.widescreen = parse_int_clamped(v, cfg.widescreen ? 1 : 0, 0, 1) != 0;
    }
    if (const int wsFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--widescreen"); wsFlag >= 0) {
        cfg.widescreen = (wsFlag != 0);
    }
    if (const int subFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--fmv-subtitles"); subFlag >= 0) {
        cfg.fmvSubtitles = (subFlag != 0);
    }
    if (std::string v = read_env_utf8(L"HSJ_HD_2D"); !v.empty()) {
        cfg.hd2d = parse_int_clamped(v, cfg.hd2d ? 1 : 0, 0, 1) != 0;
    }
    if (const int hdFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--hd-2d"); hdFlag >= 0) {
        cfg.hd2d = (hdFlag != 0);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-dump-every"); !v.empty()) {
        cfg.qaDumpEveryN = parse_int_clamped(v, cfg.qaDumpEveryN, 1, 10000);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-dump-max"); !v.empty()) {
        cfg.qaDumpMaxFrames = parse_int_clamped(v, cfg.qaDumpMaxFrames, 1, 10000);
    }
    if (std::string v = read_env_utf8(L"HSJ_QA_EXIT_AFTER_DUMPS"); !v.empty()) {
        cfg.qaExitAfterDumps = parse_int_clamped(v, cfg.qaExitAfterDumps, 0, 10000);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-exit-after-dumps"); !v.empty()) {
        cfg.qaExitAfterDumps = parse_int_clamped(v, cfg.qaExitAfterDumps, 0, 10000);
    }
    if (const int skip = parse_tribool_flag_from_cmdline(cmdLine, L"--qa-skip-intro"); skip >= 0) {
        cfg.qaSkipIntro = (skip != 0);
    }
    if (std::string v = read_env_utf8(L"HSJ_QA_SCENE"); !v.empty()) {
        cfg.qaScene = lower_ascii(trim(v));
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-scene"); !v.empty()) {
        cfg.qaScene = lower_ascii(trim(v));
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-movie"); !v.empty()) {
        cfg.qaMovie = v;
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-movie-frame"); !v.empty()) {
        cfg.qaMovieFrame = parse_int_clamped(v, 0, 0, 100000);
    }
    if (std::string v = read_env_utf8(L"HSJ_QA_MAP"); !v.empty()) {
        cfg.qaMap = lower_ascii(trim(v));
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-map"); !v.empty()) {
        cfg.qaMap = lower_ascii(trim(v));
    }
    if (std::string v = read_env_utf8(L"HSJ_QA_EVE_GROUP"); !v.empty()) {
        cfg.qaEveGroup = parse_int_clamped(v, -1, 0, 1024);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-eve-group"); !v.empty()) {
        cfg.qaEveGroup = parse_int_clamped(v, -1, 0, 1024);
    }
    if (std::string v = read_env_utf8(L"HSJ_QA_SHOP"); !v.empty()) {
        cfg.qaShopId = parse_int_clamped(v, 0, 0, 1024);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-shop"); !v.empty()) {
        cfg.qaShopId = parse_int_clamped(v, 0, 0, 1024);
    }
    if (std::string v = read_env_utf8(L"HSJ_QA_BATTLE"); !v.empty()) {
        cfg.qaBattleId = parse_int_clamped(v, -1, 0, 1024);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-battle"); !v.empty()) {
        cfg.qaBattleId = parse_int_clamped(v, -1, 0, 1024);
    }
    return cfg;
}

const char* crt_mode_name(CrtMode mode) {
    switch (mode) {
        case CrtMode::Off: return "off";
        case CrtMode::ApertureGrille: return "aperture_grille";
        case CrtMode::SlotMask: return "slot_mask";
    }
    return "off";
}

const char* pixel_format_name(SurfacePixelFormat fmt) {
    switch (fmt) {
        case SurfacePixelFormat::Rgb565: return "rgb565";
        case SurfacePixelFormat::Rgb555: return "rgb555";
    }
    return "rgb565";
}

} // namespace hsj

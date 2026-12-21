#include "config.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace smzz {
namespace {

std::string trim(std::string s) {
    auto is_space = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), is_space));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), is_space).base(), s.end());
    return s;
}

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

int parse_int_clamped(const std::string& v, int fallback, int lo, int hi) {
    char* end = nullptr;
    long parsed = std::strtol(v.c_str(), &end, 10);
    if (end == v.c_str()) return fallback;
    return std::clamp(static_cast<int>(parsed), lo, hi);
}

float parse_float_clamped(const std::string& v, float fallback, float lo, float hi) {
    char* end = nullptr;
    float parsed = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(parsed)) return fallback;
    return std::clamp(parsed, lo, hi);
}

std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string parse_qa_dump_from_cmdline(const std::wstring& cmdLine) {
    const std::wstring flag = L"--qa-dump";
    size_t searchFrom = 0;
    while (searchFrom < cmdLine.size()) {
        size_t pos = cmdLine.find(flag, searchFrom);
        if (pos == std::wstring::npos) return {};
        const bool validLead = (pos == 0 || cmdLine[pos - 1] == L' ' || cmdLine[pos - 1] == L'\t');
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
        if (valPos >= cmdLine.size()) return {};

        std::wstring dir;
        if (cmdLine[valPos] == L'"') {
            ++valPos;
            size_t end = cmdLine.find(L'"', valPos);
            dir = (end == std::wstring::npos) ? cmdLine.substr(valPos) : cmdLine.substr(valPos, end - valPos);
        } else {
            size_t end = cmdLine.find_first_of(L" \t", valPos);
            dir = (end == std::wstring::npos) ? cmdLine.substr(valPos) : cmdLine.substr(valPos, end - valPos);
        }
        return wide_to_utf8(dir);
    }
    return {};
}

std::string read_env_utf8(const wchar_t* name) {
    wchar_t envBuf[MAX_PATH * 2] = {};
    DWORD envLen = GetEnvironmentVariableW(name, envBuf, static_cast<DWORD>(std::size(envBuf)));
    if (envLen > 0 && envLen < std::size(envBuf)) {
        return wide_to_utf8(std::wstring(envBuf, envLen));
    }
    return {};
}

int parse_tribool_flag_from_cmdline(const std::wstring& cmdLine, const std::wstring& flag, size_t* outLastPos = nullptr) {
    // Returns -1 if absent, 0 if disabled, 1 if enabled (last occurrence wins).
    int result = -1;
    size_t searchFrom = 0;
    while (searchFrom < cmdLine.size()) {
        size_t pos = cmdLine.find(flag, searchFrom);
        if (pos == std::wstring::npos) break;
        const bool validLead = (pos == 0 || cmdLine[pos - 1] == L' ' || cmdLine[pos - 1] == L'\t');
        const size_t after = pos + flag.size();
        if (!validLead) {
            searchFrom = after;
            continue;
        }
        if (after == cmdLine.size() || cmdLine[after] == L' ' || cmdLine[after] == L'\t') {
            result = 1;
            if (outLastPos) *outLastPos = pos;
        } else if (cmdLine[after] == L'=' && after + 1 < cmdLine.size()) {
            const wchar_t c = cmdLine[after + 1];
            if (c == L'0' || c == L'f' || c == L'F' || c == L'n' || c == L'N') {
                result = 0;
                if (outLastPos) *outLastPos = pos;
            } else if (c == L'1' || c == L't' || c == L'T' || c == L'y' || c == L'Y') {
                result = 1;
                if (outLastPos) *outLastPos = pos;
            }
        }
        searchFrom = after;
    }
    return result;
}

std::string parse_string_flag_from_cmdline(const std::wstring& cmdLine, const std::wstring& flag) {
    // Supports `--flag=val` and `--flag val` (last occurrence wins).
    std::string result;
    size_t searchFrom = 0;
    while (searchFrom < cmdLine.size()) {
        size_t pos = cmdLine.find(flag, searchFrom);
        if (pos == std::wstring::npos) break;
        const bool validLead = (pos == 0 || cmdLine[pos - 1] == L' ' || cmdLine[pos - 1] == L'\t');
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
        if (cmdLine[valPos] == L'"') {
            ++valPos;
            size_t end = cmdLine.find(L'"', valPos);
            val = (end == std::wstring::npos) ? cmdLine.substr(valPos) : cmdLine.substr(valPos, end - valPos);
            nextPos = (end == std::wstring::npos) ? cmdLine.size() : (end + 1);
        } else {
            size_t end = cmdLine.find_first_of(L" \t", valPos);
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

bool parse_bool_value(const std::string& raw, bool fallback) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return true;
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return false;
    return fallback;
}

bool parse_crt_mode_value(const std::string& raw, CrtMode& outMode) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "off" || lv == "none" || lv == "0") {
        outMode = CrtMode::Off;
        return true;
    }
    if (lv == "lottes" || lv == "lottes_shadow" || lv == "aperture_grille" || lv == "1") {
        outMode = CrtMode::Lottes;
        return true;
    }
    if (lv == "lottes_aperture" || lv == "slot_mask" || lv == "2") {
        outMode = CrtMode::LottesAperture;
        return true;
    }
    return false;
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
    bool sawBorderless = false;
    while (std::getline(iss, line)) {
        size_t comment = line.find_first_of(";#");
        if (comment != std::string::npos) line.resize(comment);
        line = trim(line);
        if (line.empty() || line.front() == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = lower_ascii(trim(line.substr(0, eq)));
        std::string val = trim(line.substr(eq + 1));

        if (key == "window_width") {
            cfg.windowWidth = parse_int_clamped(val, cfg.windowWidth, 320, 7680);
        } else if (key == "window_height") {
            cfg.windowHeight = parse_int_clamped(val, cfg.windowHeight, 200, 4320);
        } else if (key == "fullscreen") {
            if (!sawBorderless) {
                cfg.fullscreen = parse_bool_value(val, cfg.fullscreen);
                cfg.borderlessWindow = cfg.fullscreen;
            }
        } else if (key == "borderless_window") {
            sawBorderless = true;
            cfg.borderlessWindow = parse_bool_value(val, cfg.borderlessWindow);
            cfg.fullscreen = cfg.borderlessWindow;
        } else if (key == "start_borderless") {
            cfg.startBorderless = parse_bool_value(val, cfg.startBorderless);
        } else if (key == "borderless_fit") {
            const std::string lv = lower_ascii(trim(val));
            if (lv == "window" || lv == "0" || lv == "false") {
                cfg.borderlessFitMonitor = false;
            } else if (lv == "monitor" || lv == "full" || lv == "1" || lv == "true") {
                cfg.borderlessFitMonitor = true;
            }
        } else if (key == "vsync") {
            cfg.vsync = parse_bool_value(val, cfg.vsync);
        } else if (key == "target_present_hz") {
            cfg.targetPresentHz = parse_int_clamped(val, cfg.targetPresentHz, 25, 240);
        } else if (key == "motion_interp") {
            cfg.motionInterp = parse_bool_value(val, cfg.motionInterp);
        } else if (key == "widescreen") {
            cfg.widescreen = parse_bool_value(val, cfg.widescreen);
        } else if (key == "hd_2d" || key == "hd2d") {
            cfg.hd2d = parse_bool_value(val, cfg.hd2d);
        } else if (key == "vwf") {
            cfg.vwf = parse_bool_value(val, cfg.vwf);
        } else if (key == "fmv_subtitles") {
            cfg.fmvSubtitles = parse_bool_value(val, cfg.fmvSubtitles);
        } else if (key == "headless") {
            cfg.headless = parse_bool_value(val, cfg.headless);
        } else if (key == "crt_mode") {
            parse_crt_mode_value(val, cfg.crtMode);
        } else if (key == "scanline_strength") {
            cfg.scanlineStrength = parse_float_clamped(val, cfg.scanlineStrength, 0.0f, 1.0f);
        } else if (key == "mask_strength") {
            cfg.maskStrength = parse_float_clamped(val, cfg.maskStrength, 0.0f, 1.0f);
        } else if (key == "bloom_strength") {
            cfg.bloomStrength = parse_float_clamped(val, cfg.bloomStrength, 0.0f, 0.5f);
        } else if (key == "crt_sharpness") {
            cfg.crtSharpness = parse_float_clamped(val, cfg.crtSharpness, 1.0f, 5.0f);
        } else if (key == "crt_curvature") {
            cfg.crtCurvature = parse_float_clamped(val, cfg.crtCurvature, 0.00f, 0.08f);
        } else if (key == "crt_brightness") {
            cfg.crtBrightness = parse_float_clamped(val, cfg.crtBrightness, 0.80f, 1.40f);
        } else if (key == "virtual_cd_drive" && !val.empty()) {
            char drv = static_cast<char>(std::toupper(static_cast<unsigned char>(val[0])));
            // smzz scans 'C'..'Y' (0x17 letters at 0x00412A14..0x00412A37)
            if (drv >= 'C' && drv <= 'Y') cfg.virtualCdDrive = drv;
        } else if (key == "lang" || key == "language") {
            cfg.lang = normalize_lang(val, cfg.lang);
        } else if (key == "qa_dump_dir") {
            cfg.qaDumpDir = val;
        } else if (key == "qa_dump_every_n") {
            cfg.qaDumpEveryN = parse_int_clamped(val, cfg.qaDumpEveryN, 1, 10000);
        } else if (key == "qa_dump_max_frames") {
            cfg.qaDumpMaxFrames = parse_int_clamped(val, cfg.qaDumpMaxFrames, 1, 10000);
        } else {
            parse_controls_ini_kv(cfg.controls, key, val);
        }
    }
    if (cfg.startBorderless) {
        cfg.borderlessWindow = true;
        cfg.fullscreen = true;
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

    if (std::string genericEnv = read_env_utf8(L"QA_DUMP_DIR"); !genericEnv.empty()) {
        cfg.qaDumpDir = genericEnv;
    }
    if (std::string smzzEnv = read_env_utf8(L"SMZZ_QA_DUMP_DIR"); !smzzEnv.empty()) {
        cfg.qaDumpDir = smzzEnv;
    }
    if (std::string cliDump = parse_qa_dump_from_cmdline(cmdLine); !cliDump.empty()) {
        cfg.qaDumpDir = cliDump;
    }

    if (std::string wsEnv = read_env_utf8(L"SMZZ_WIDESCREEN"); !wsEnv.empty()) {
        cfg.widescreen = parse_int_clamped(wsEnv, cfg.widescreen ? 1 : 0, 0, 1) != 0;
    }
    size_t wsPos = 0;
    const int wsFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--widescreen", &wsPos);
    size_t noWsPos = 0;
    const int noWsFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--no-widescreen", &noWsPos);
    if (wsFlag >= 0 && (noWsFlag < 0 || wsPos >= noWsPos)) {
        cfg.widescreen = (wsFlag != 0);
    } else if (noWsFlag >= 0) {
        cfg.widescreen = false;
    }

    if (std::string hdEnv = read_env_utf8(L"SMZZ_HD_2D"); !hdEnv.empty()) {
        cfg.hd2d = parse_int_clamped(hdEnv, cfg.hd2d ? 1 : 0, 0, 1) != 0;
    }
    if (const int hdFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--hd-2d"); hdFlag >= 0) {
        cfg.hd2d = (hdFlag != 0);
    }

    if (std::string hlEnv = read_env_utf8(L"SMZZ_HEADLESS"); !hlEnv.empty()) {
        cfg.headless = parse_int_clamped(hlEnv, cfg.headless ? 1 : 0, 0, 1) != 0;
    }
    if (const int hlFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--headless"); hlFlag >= 0) {
        cfg.headless = (hlFlag != 0);
    }

    if (std::string langEnv = read_env_utf8(L"SMZZ_LANG"); !langEnv.empty()) {
        cfg.lang = normalize_lang(langEnv, cfg.lang);
    }
    if (std::string langCli = parse_string_flag_from_cmdline(cmdLine, L"--lang"); !langCli.empty()) {
        cfg.lang = normalize_lang(langCli, cfg.lang);
    }
    if (std::string crtCli = parse_string_flag_from_cmdline(cmdLine, L"--crt"); !crtCli.empty()) {
        parse_crt_mode_value(crtCli, cfg.crtMode);
    }
    if (std::string everyCli = parse_string_flag_from_cmdline(cmdLine, L"--qa-dump-every"); !everyCli.empty()) {
        cfg.qaDumpEveryN = parse_int_clamped(everyCli, cfg.qaDumpEveryN, 1, 10000);
    }
    if (std::string maxCli = parse_string_flag_from_cmdline(cmdLine, L"--qa-dump-max"); !maxCli.empty()) {
        cfg.qaDumpMaxFrames = parse_int_clamped(maxCli, cfg.qaDumpMaxFrames, 1, 10000);
    }
    if (std::string mvCli = parse_string_flag_from_cmdline(cmdLine, L"--qa-movie"); !mvCli.empty()) {
        cfg.qaMovie = trim(mvCli);
    }
    if (std::string mfCli = parse_string_flag_from_cmdline(cmdLine, L"--qa-movie-frame"); !mfCli.empty()) {
        cfg.qaMovieFrame = parse_int_clamped(mfCli, 0, 0, 100000);
    }
    size_t miPos = 0;
    const int miFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--motion-interp", &miPos);
    size_t noMiPos = 0;
    const int noMiFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--no-motion-interp", &noMiPos);
    if (miFlag >= 0 && (noMiFlag < 0 || miPos >= noMiPos)) {
        cfg.motionInterp = (miFlag != 0);
    } else if (noMiFlag >= 0) {
        cfg.motionInterp = (noMiFlag == 0);
    }
    if (const int vwfFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--vwf"); vwfFlag >= 0) {
        cfg.vwf = (vwfFlag != 0);
    }
    if (const int subFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--fmv-subtitles"); subFlag >= 0) {
        cfg.fmvSubtitles = (subFlag != 0);
    }
    size_t sbPos = 0, bPos = 0;
    const int sbFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--start-borderless", &sbPos);
    const int bFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--borderless", &bPos);
    if (sbFlag >= 0) {
        cfg.startBorderless = (sbFlag != 0);
        if (bFlag < 0 || sbPos >= bPos) {
            cfg.borderlessWindow = cfg.startBorderless;
            cfg.fullscreen = cfg.startBorderless;
        }
    }
    if (bFlag >= 0 && (sbFlag < 0 || bPos >= sbPos || !cfg.startBorderless)) {
        cfg.borderlessWindow = (bFlag != 0);
        cfg.fullscreen = cfg.borderlessWindow;
    }
    if (std::string alphaCli = parse_string_flag_from_cmdline(cmdLine, L"--qa-interp-alpha"); !alphaCli.empty()) {
        cfg.qaInterpAlpha = parse_float_clamped(alphaCli, cfg.qaInterpAlpha, 0.0f, 1.0f);
    }
    if (std::string menuCli = parse_string_flag_from_cmdline(cmdLine, L"--qa-open-menu"); !menuCli.empty()) {
        cfg.qaOpenMenu = parse_int_clamped(menuCli, cfg.qaOpenMenu, 0, 3);
    }
    return cfg;
}

bool save_runtime_config_ini(const std::wstring& iniPath, const RuntimeConfig& cfg) {
    if (iniPath.empty() || cfg.headless) return false;
    const std::wstring tmpPath = iniPath + L".tmp";
    {
        std::ofstream ofs(tmpPath.c_str(), std::ios::binary | std::ios::trunc);
        if (!ofs) return false;

        const int bw = (cfg.borderlessWindow || cfg.fullscreen) ? 1 : 0;
        const float scanline = std::clamp(cfg.scanlineStrength, 0.0f, 1.0f);
        const float mask = std::clamp(cfg.maskStrength, 0.0f, 1.0f);
        const float bloom = std::clamp(cfg.bloomStrength, 0.0f, 0.5f);
        const float sharpness = std::clamp(cfg.crtSharpness, 1.0f, 5.0f);
        const float curvature = std::clamp(cfg.crtCurvature, 0.00f, 0.08f);
        const float brightness = std::clamp(cfg.crtBrightness, 0.80f, 1.40f);
        const std::string lang = (lower_ascii(cfg.lang) == "zh") ? "zh" : "en";
        const char cdDrive = (cfg.virtualCdDrive >= 'C' && cfg.virtualCdDrive <= 'Y') ? cfg.virtualCdDrive : 'Y';

        char fbuf[256] = {};
        ofs << "; smzz_runtime.ini - Modern Win11 Runtime for Tiandi Jie: Shenmo Zhizun Zhuan (1999)\n"
            << "; Hotkeys: F1 / Home = In-Game Settings & CRT Menu | F8 = 60Hz Motion Interp | F9 = CRT Preset | F11 = Borderless Window\n\n"
            << "[video]\n"
            << "; Output window resolution (1920x1080 for 1080p, 3840x2160 for 4K)\n"
            << "; Non-stretched PAR 1:1.2 is always enforced:\n"
            << ";   320x200 (4:3 fixed screens / Bink FMVs) -> 1440x1080 (1080p) / 2880x2160 (4K) centered\n"
            << ";   428x200 (true 16:9 map widescreen) -> full 1920x1080 / 3840x2160 without stretching\n"
            << "window_width=" << std::clamp(cfg.windowWidth, 320, 7680) << "\n"
            << "window_height=" << std::clamp(cfg.windowHeight, 200, 4320) << "\n"
            << "fullscreen=" << bw << "\n"
            << "borderless_window=" << bw << "\n"
            << "start_borderless=" << (cfg.startBorderless ? 1 : 0) << "\n"
            << "borderless_fit=" << (cfg.borderlessFitMonitor ? "monitor" : "window") << "\n"
            << "vsync=" << (cfg.vsync ? 1 : 0) << "\n"
            << "target_present_hz=" << std::clamp(cfg.targetPresentHz, 25, 240) << "\n"
            << "; 1 = 25 Hz -> 60 Hz+ motion-compensated camera/sprite & temporal subframe interpolation (toggle live with F8)\n"
            << "motion_interp=" << (cfg.motionInterp ? 1 : 0) << "\n"
            << "widescreen=" << (cfg.widescreen ? 1 : 0) << "\n"
            << "; 4x HD overlay exclusively for the 92 Bucket-B illustrated 2D .SAF assets (0 = off, 1 = on)\n"
            << "hd_2d=" << (cfg.hd2d ? 1 : 0) << "\n\n"
            << "[crt]\n"
            << "; crt_mode: 0/off = sharp pixel, 1/lottes = CRT-Lottes Shadow Mask, 2/lottes_aperture = CRT-Lottes Aperture Grille\n"
            << "crt_mode=" << crt_mode_name(cfg.crtMode) << "\n";
        std::snprintf(
            fbuf, sizeof(fbuf),
            "scanline_strength=%.2f\nmask_strength=%.2f\nbloom_strength=%.2f\n"
            "crt_sharpness=%.2f\ncrt_curvature=%.3f\ncrt_brightness=%.2f\n",
            scanline, mask, bloom, sharpness, curvature, brightness);
        ofs << fbuf << "\n"
            << "[nocd]\n"
            << "; Virtual CD-ROM drive letter scanned by smzz (must be in C..Y)\n"
            << "virtual_cd_drive=" << cdDrive << "\n\n"
            << "[l10n]\n"
            << "; Active language: en (non-destructive en/ overlay + CFont VWF + RAM .EXE strings) or zh (original)\n"
            << "lang=" << lang << "\n"
            << "vwf=" << (cfg.vwf ? 1 : 0) << "\n"
            << "fmv_subtitles=" << (cfg.fmvSubtitles ? 1 : 0) << "\n\n"
            << "[qa]\n"
            << "headless=0\n"
            << "qa_dump_dir=\n"
            << "qa_dump_every_n=1\n"
            << "qa_dump_max_frames=60\n";
        write_controls_ini_section(ofs, cfg.controls);
        ofs.flush();
        if (!ofs) {
            ofs.close();
            DeleteFileW(tmpPath.c_str());
            return false;
        }
    }

    if (MoveFileExW(tmpPath.c_str(), iniPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    const BOOL copied = CopyFileW(tmpPath.c_str(), iniPath.c_str(), FALSE);
    DeleteFileW(tmpPath.c_str());
    return copied != FALSE;
}

const char* crt_mode_name(CrtMode mode) {
    switch (mode) {
        case CrtMode::Off: return "off";
        case CrtMode::Lottes: return "lottes";
        case CrtMode::LottesAperture: return "lottes_aperture";
    }
    return "off";
}

} // namespace smzz

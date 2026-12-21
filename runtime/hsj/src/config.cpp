#include "config.h"

#include "runtime_util.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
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

int parse_tribool_flag_from_cmdline(
    const std::wstring& cmdLine,
    const std::wstring& flag,
    size_t* outLastPos = nullptr) {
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

bool parse_bool_value(const std::string& raw, bool fallback) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "1" || lv == "true" || lv == "yes" || lv == "on") return true;
    if (lv == "0" || lv == "false" || lv == "no" || lv == "off") return false;
    return fallback;
}

std::string normalize_lang(const std::string& raw, const std::string& fallback) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "en" || lv == "zh") return lv;
    return fallback;
}

CrtMode parse_crt_mode(const std::string& raw, CrtMode fallback) {
    const std::string lv = lower_ascii(trim(raw));
    if (lv == "off" || lv == "none" || lv == "0") return CrtMode::Off;
    if (lv == "lottes" || lv == "lottes_shadow" || lv == "aperture_grille" || lv == "1") return CrtMode::Lottes;
    if (lv == "lottes_aperture" || lv == "slot_mask" || lv == "2") return CrtMode::LottesAperture;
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
    bool sawBorderless = false;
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
            cfg.vsync = parse_int_clamped(val, 1, 0, 1) != 0;
        } else if (key == "target_present_hz") {
            cfg.targetPresentHz = parse_int_clamped(val, cfg.targetPresentHz, 20, 240);
        } else if (key == "motion_interp") {
            cfg.motionInterp = parse_bool_value(val, cfg.motionInterp);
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
        } else if (key == "crt_sharpness") {
            cfg.crtSharpness = parse_float_clamped(val, cfg.crtSharpness, 1.0f, 5.0f);
        } else if (key == "crt_curvature") {
            cfg.crtCurvature = parse_float_clamped(val, cfg.crtCurvature, 0.00f, 0.08f);
        } else if (key == "crt_brightness") {
            cfg.crtBrightness = parse_float_clamped(val, cfg.crtBrightness, 0.80f, 1.40f);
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
    size_t miPos = 0, noMiPos = 0;
    const int miFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--motion-interp", &miPos);
    const int noMiFlag = parse_tribool_flag_from_cmdline(cmdLine, L"--no-motion-interp", &noMiPos);
    if (miFlag >= 0 && (noMiFlag < 0 || miPos >= noMiPos)) {
        cfg.motionInterp = (miFlag != 0);
    } else if (noMiFlag >= 0) {
        cfg.motionInterp = (noMiFlag == 0);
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
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-interp-alpha"); !v.empty()) {
        cfg.qaInterpAlpha = parse_float_clamped(v, cfg.qaInterpAlpha, 0.0f, 1.0f);
    }
    if (std::string v = parse_string_flag_from_cmdline(cmdLine, L"--qa-open-menu"); !v.empty()) {
        cfg.qaOpenMenu = parse_int_clamped(v, cfg.qaOpenMenu, 0, 3);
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
        const std::string lang = (lower_ascii(cfg.language) == "zh") ? "zh" : "en";
        const std::string logFile = cfg.logFile.empty() ? std::string("hsj_runtime.log") : cfg.logFile;

        char fbuf[256] = {};
        ofs << "; Tiandi Jie Gaiden: Huan Shen Jie (hsj, 2002 v1.06E) - Windows 11 Modern Runtime (HsjNative.exe)\n"
            << "; Launch Exe\\HsjNative.exe directly (0% Rpg.exe / 0% protect.dll StarForce).\n"
            << "; Hotkeys: F1 / Home = In-Game Settings & CRT Menu, F8 = 60Hz Motion Interp, F9 = CRT Preset, F11 = Borderless Window.\n\n"
            << "[display]\n"
            << "window_width=" << std::clamp(cfg.windowWidth, 640, 7680) << "\n"
            << "window_height=" << std::clamp(cfg.windowHeight, 400, 4320) << "\n"
            << "fullscreen=" << bw << "\n"
            << "borderless_window=" << bw << "\n"
            << "start_borderless=" << (cfg.startBorderless ? 1 : 0) << "\n"
            << "borderless_fit=" << (cfg.borderlessFitMonitor ? "monitor" : "window") << "\n"
            << "vsync=" << (cfg.vsync ? 1 : 0) << "\n"
            << "target_present_hz=" << std::clamp(cfg.targetPresentHz, 20, 240) << "\n"
            << "; 1 = decouple 25 Hz logic from 60 Hz+ interpolated motion, camera & temporal frame smoothing (F8)\n"
            << "motion_interp=" << (cfg.motionInterp ? 1 : 0) << "\n"
            << "; 16-bit internal surface pixel format used by HsjNative.exe: rgb565 or rgb555\n"
            << "pixel_format=" << pixel_format_name(cfg.pixelFormat) << "\n\n"
            << "[crt]\n"
            << "; CRT shader preset: off, lottes (Shadow Mask), lottes_aperture (Aperture Grille) (F9)\n"
            << "crt_mode=" << crt_mode_name(cfg.crtMode) << "\n";
        std::snprintf(
            fbuf, sizeof(fbuf),
            "scanline_strength=%.2f\nmask_strength=%.2f\nbloom_strength=%.2f\n"
            "crt_sharpness=%.2f\ncrt_curvature=%.3f\ncrt_brightness=%.2f\n",
            scanline, mask, bloom, sharpness, curvature, brightness);
        ofs << fbuf << "\n"
            << "[nocd]\n"
            << "; Virtual CD-ROM drive letter returned by GetDriveTypeA / GetVolumeInformationA (\"PLAY_DISC\")\n"
            << "virtual_cd_drive=" << ((cfg.virtualCdDrive >= 'A' && cfg.virtualCdDrive <= 'Z') ? cfg.virtualCdDrive : 'H') << "\n\n"
            << "[l10n]\n"
            << "; en = transparent ..\\en\\ non-destructive overlay | zh = original Traditional Chinese assets\n"
            << "language=" << lang << "\n"
            << "vwf=" << (cfg.vwf ? 1 : 0) << "\n"
            << "; 1 = real 16:9 widescreen (856x480) support + automatic PAR 1:1 pillarbox\n"
            << "widescreen=" << (cfg.widescreen ? 1 : 0) << "\n"
            << "; 1 = render frame-synced English subtitles over Bink FMVs\n"
            << "fmv_subtitles=" << (cfg.fmvSubtitles ? 1 : 0) << "\n"
            << "; 1 = 4x HD compositor exclusively for Bucket-B 2D illustrated art (0% pixel art touched)\n"
            << "hd_2d=" << (cfg.hd2d ? 1 : 0) << "\n\n"
            << "[qa]\n"
            << "headless=0\n"
            << "qa_dump_dir=\n"
            << "qa_dump_every_n=1\n"
            << "qa_dump_max_frames=60\n"
            << "qa_exit_after_dumps=0\n\n"
            << "[debug]\n"
            << "log_file=" << logFile << "\n";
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

const char* pixel_format_name(SurfacePixelFormat fmt) {
    switch (fmt) {
        case SurfacePixelFormat::Rgb565: return "rgb565";
        case SurfacePixelFormat::Rgb555: return "rgb555";
    }
    return "rgb565";
}

} // namespace hsj

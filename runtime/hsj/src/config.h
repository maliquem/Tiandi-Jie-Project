#pragma once

#include <string>

namespace hsj {

enum class CrtMode : int {
    Off = 0,
    ApertureGrille = 1,
    SlotMask = 2,
};

enum class SurfacePixelFormat : int {
    Rgb565 = 0,
    Rgb555 = 1,
};

struct RuntimeConfig {
    int windowWidth = 1920;
    int windowHeight = 1080;
    bool fullscreen = false;
    bool vsync = true;
    int targetPresentHz = 60;
    SurfacePixelFormat pixelFormat = SurfacePixelFormat::Rgb565;

    CrtMode crtMode = CrtMode::ApertureGrille;
    float scanlineStrength = 0.35f;
    float maskStrength = 0.25f;
    float bloomStrength = 0.08f;

    char virtualCdDrive = 'H';

    std::string language = "en";
    bool vwf = true;
    bool widescreen = true;
    bool fmvSubtitles = true;
    bool hd2d = true;

    bool headless = false;
    std::string qaDumpDir;
    int qaDumpEveryN = 1;
    int qaDumpMaxFrames = 60;
    int qaExitAfterDumps = 0;
    bool qaSkipIntro = false;
    std::string qaScene;
    std::string qaMovie;
    int qaMovieFrame = 0;
    std::string qaMap;
    int qaEveGroup = -1;
    int qaShopId = 0;
    int qaBattleId = -1;

    std::string logFile = "hsj_runtime.log";
};

RuntimeConfig parse_config_text(const std::string& iniText);
RuntimeConfig load_runtime_config(const std::wstring& iniPath, const std::wstring& cmdLine);
const char* crt_mode_name(CrtMode mode);
const char* pixel_format_name(SurfacePixelFormat fmt);

} // namespace hsj

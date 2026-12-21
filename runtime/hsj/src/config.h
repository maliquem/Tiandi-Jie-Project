#pragma once

#include "input_mapper.h"

#include <string>

namespace hsj {

enum class CrtMode : int {
    Off = 0,
    Lottes = 1,
    LottesAperture = 2,
};

enum class SurfacePixelFormat : int {
    Rgb565 = 0,
    Rgb555 = 1,
};

struct RuntimeConfig {
    int windowWidth = 1920;
    int windowHeight = 1080;
    bool fullscreen = false;
    bool borderlessWindow = false;
    bool startBorderless = false;
    bool borderlessFitMonitor = true;
    bool vsync = true;
    int targetPresentHz = 60;
    bool motionInterp = true;
    SurfacePixelFormat pixelFormat = SurfacePixelFormat::Rgb565;

    CrtMode crtMode = CrtMode::Lottes;
    float scanlineStrength = 0.35f;
    float maskStrength = 0.25f;
    float bloomStrength = 0.08f;
    float crtSharpness = 3.0f;
    float crtCurvature = 0.00f;
    float crtBrightness = 1.00f;

    char virtualCdDrive = 'H';

    std::string language = "en";
    bool vwf = true;
    bool widescreen = true;
    bool fmvSubtitles = true;
    bool hd2d = true;

    bool headless = false;
    int qaOpenMenu = 0;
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
    float qaInterpAlpha = -1.0f;

    std::string logFile = "hsj_runtime.log";

    InputBindings controls = make_default_input_bindings();
};

RuntimeConfig parse_config_text(const std::string& iniText);
RuntimeConfig load_runtime_config(const std::wstring& iniPath, const std::wstring& cmdLine);
bool save_runtime_config_ini(const std::wstring& iniPath, const RuntimeConfig& cfg);
const char* crt_mode_name(CrtMode mode);
const char* pixel_format_name(SurfacePixelFormat fmt);

} // namespace hsj

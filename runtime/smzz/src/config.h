#pragma once

#include "input_mapper.h"

#include <string>

namespace smzz {

enum class CrtMode : int {
    Off = 0,
    Lottes = 1,
    LottesAperture = 2,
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
    bool widescreen = true;
    bool hd2d = true;
    bool vwf = true;
    bool fmvSubtitles = true;
    bool headless = false;

    CrtMode crtMode = CrtMode::Lottes;
    float scanlineStrength = 0.35f;
    float maskStrength = 0.25f;
    float bloomStrength = 0.08f;
    float crtSharpness = 3.0f;
    float crtCurvature = 0.00f;
    float crtBrightness = 1.00f;

    char virtualCdDrive = 'Y';

    std::string lang = "en";

    int qaOpenMenu = 0;
    std::string qaDumpDir;
    int qaDumpEveryN = 1;
    int qaDumpMaxFrames = 60;
    std::string qaMovie;
    int qaMovieFrame = 0;
    float qaInterpAlpha = -1.0f;

    InputBindings controls = make_default_input_bindings();
};

RuntimeConfig parse_config_text(const std::string& iniText);
RuntimeConfig load_runtime_config(const std::wstring& iniPath, const std::wstring& cmdLine);
bool save_runtime_config_ini(const std::wstring& iniPath, const RuntimeConfig& cfg);
const char* crt_mode_name(CrtMode mode);

} // namespace smzz

#pragma once

#include <string>

namespace smzz {

enum class CrtMode : int {
    Off = 0,
    ApertureGrille = 1,
    SlotMask = 2,
};

struct RuntimeConfig {
    int windowWidth = 1920;
    int windowHeight = 1080;
    bool fullscreen = false;
    bool vsync = true;
    int targetPresentHz = 60;
    bool widescreen = true;
    bool hd2d = true;
    bool headless = false;

    CrtMode crtMode = CrtMode::ApertureGrille;
    float scanlineStrength = 0.35f;
    float maskStrength = 0.25f;
    float bloomStrength = 0.08f;

    char virtualCdDrive = 'Y';

    std::string lang = "en";

    std::string qaDumpDir;
    int qaDumpEveryN = 1;
    int qaDumpMaxFrames = 60;
    std::string qaMovie;
    int qaMovieFrame = 0;
};

RuntimeConfig parse_config_text(const std::string& iniText);
RuntimeConfig load_runtime_config(const std::wstring& iniPath, const std::wstring& cmdLine);
const char* crt_mode_name(CrtMode mode);

} // namespace smzz

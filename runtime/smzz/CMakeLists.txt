cmake_minimum_required(VERSION 3.20)
project(smzz_runtime LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "smzz_runtime must be built as 32-bit x86 Win32 (-A Win32). Detected pointer size: ${CMAKE_SIZEOF_VOID_P}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(smzz_core STATIC
    src/config.h
    src/config.cpp
    src/runtime_util.h
    src/pixel_math.h
    src/pixel_math.cpp
    src/png_writer.h
    src/png_writer.cpp
    src/d3d11_presenter.h
    src/d3d11_presenter.cpp
    src/iat_hook.h
    src/iat_hook.cpp
    src/widescreen_patch.h
    src/widescreen_patch.cpp
    src/l10n_hook.h
    src/l10n_hook.cpp
    src/hd_2d.h
    src/hd_2d.cpp
    src/input_mapper.h
    src/input_mapper.cpp
    src/overlay_menu.h
    src/overlay_menu.cpp
    src/hooks.h
    src/hooks.cpp
)

target_include_directories(smzz_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(smzz_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    target_compile_options(smzz_core PRIVATE /W4 /EHsc /utf-8)
elseif(MINGW)
    target_compile_options(smzz_core PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter -Wno-microsoft-exception-spec)
endif()

target_link_libraries(smzz_core PUBLIC
    d3d11
    dxgi
    d3dcompiler
    user32
    gdi32
    advapi32
    winmm
    ole32
    windowscodecs
)

add_library(ddraw SHARED
    src/ddraw_proxy.cpp
    ddraw.def
)
target_link_libraries(ddraw PRIVATE smzz_core)
if(MSVC)
    target_compile_options(ddraw PRIVATE /W4 /EHsc /utf-8)
elseif(MINGW)
    target_compile_options(ddraw PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter)
    target_link_options(ddraw PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--kill-at)
endif()
set_target_properties(ddraw PROPERTIES
    OUTPUT_NAME "ddraw"
    PREFIX ""
)

add_executable(smzz_runtime_tests
    tests/smzz_runtime_tests.cpp
)
target_link_libraries(smzz_runtime_tests PRIVATE smzz_core)
if(MSVC)
    target_compile_options(smzz_runtime_tests PRIVATE /W4 /EHsc /utf-8)
elseif(MINGW)
    target_compile_options(smzz_runtime_tests PRIVATE -Wall -Wextra -Wno-missing-field-initializers -Wno-unused-parameter)
    target_link_options(smzz_runtime_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

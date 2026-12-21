cmake_minimum_required(VERSION 3.20)
project(hsj_runtime LANGUAGES CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "hsj_runtime must be built as 32-bit x86 Win32 (-A Win32). Detected pointer size: ${CMAKE_SIZEOF_VOID_P}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_library(hsj_core STATIC
    src/runtime_util.h
    src/config.h
    src/config.cpp
    src/binary_verify.h
    src/binary_verify.cpp
    src/pixel_math.h
    src/pixel_math.cpp
    src/png_writer.h
    src/png_writer.cpp
    src/d3d11_presenter.h
    src/d3d11_presenter.cpp
    src/iat_hook.h
    src/iat_hook.cpp
    src/fmv_subtitles.h
    src/fmv_subtitles.cpp
    src/hd_texture_pack.h
    src/hd_texture_pack.cpp
    src/input_mapper.h
    src/input_mapper.cpp
    src/overlay_menu.h
    src/overlay_menu.cpp
    src/ddraw_com.h
    src/ddraw_com.cpp
    src/hooks.h
    src/hooks.cpp
    src/native/vfs.h
    src/native/vfs.cpp
    src/native/sf2_sprite.h
    src/native/sf2_sprite.cpp
    src/native/vwf_font.h
    src/native/vwf_font.cpp
    src/native/bink_player.h
    src/native/bink_player.cpp
    src/native/bass_audio.h
    src/native/bass_audio.cpp
    src/native/battle_scene.h
    src/native/battle_scene.cpp
    src/native/campaign_state.h
    src/native/campaign_state.cpp
    src/native/game_tables.h
    src/native/game_tables.cpp
    src/native/camp_menu.h
    src/native/camp_menu.cpp
    src/native/field_map.h
    src/native/field_map.cpp
    src/native/dialogue_box.h
    src/native/dialogue_box.cpp
    src/native/eve_vm.h
    src/native/eve_vm.cpp
    src/native/field_scene.h
    src/native/field_scene.cpp
    src/native/title_scene.h
    src/native/title_scene.cpp
)

target_include_directories(hsj_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(hsj_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    target_compile_options(hsj_core PRIVATE /W4 /EHsc /utf-8)
else()
    target_compile_options(hsj_core PRIVATE -Wall -Wextra -Wno-microsoft-exception-spec)
endif()

target_link_libraries(hsj_core PUBLIC
    d3d11
    dxgi
    d3dcompiler
    user32
    gdi32
    advapi32
    shlwapi
    winmm
    ole32
    windowscodecs
)

add_library(ddraw SHARED
    src/ddraw_proxy.cpp
    ddraw.def
)
target_link_libraries(ddraw PRIVATE hsj_core)
if(MSVC)
    target_compile_options(ddraw PRIVATE /W4 /EHsc /utf-8)
else()
    target_compile_options(ddraw PRIVATE -Wall -Wextra)
    target_link_options(ddraw PRIVATE -static -static-libgcc -static-libstdc++)
endif()
set_target_properties(ddraw PROPERTIES
    OUTPUT_NAME "ddraw"
    PREFIX ""
)

add_executable(HsjNative WIN32
    native_main.cpp
)
target_link_libraries(HsjNative PRIVATE hsj_core)
if(MSVC)
    target_compile_options(HsjNative PRIVATE /W4 /EHsc /utf-8)
else()
    target_compile_options(HsjNative PRIVATE -Wall -Wextra)
    target_link_options(HsjNative PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_executable(hsj_runtime_tests
    tests/hsj_runtime_tests.cpp
)
target_link_libraries(hsj_runtime_tests PRIVATE hsj_core)
if(MSVC)
    target_compile_options(hsj_runtime_tests PRIVATE /W4 /EHsc /utf-8)
else()
    target_compile_options(hsj_runtime_tests PRIVATE -Wall -Wextra)
    target_link_options(hsj_runtime_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_test(NAME hsj_runtime_tests COMMAND hsj_runtime_tests)

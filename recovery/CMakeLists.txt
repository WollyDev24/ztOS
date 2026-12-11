cmake_minimum_required(VERSION 3.16)
project(ztrecovery LANGUAGES C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

option(ZT_BUILD_ARM64 "Build static arm64 recovery binary for device" OFF)
set(ZT_AARCH64_SYSROOT "" CACHE PATH "Path to static aarch64 sysroot")

set(ZRNUI_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZRNUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZRNUI_WITH_GL OFF CACHE BOOL "" FORCE)

if(ZT_BUILD_ARM64)
    set(ZRNUI_FONT_DIR "/res/ztrecovery/fonts" CACHE PATH "" FORCE)
    set(ZRNUI_THEME_FILE "/res/ztrecovery/theme.ini" CACHE FILEPATH "" FORCE)
else()
    set(ZRNUI_FONT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/zrn-sdk/zrnui/fonts/selawik" CACHE PATH "" FORCE)
    set(ZRNUI_THEME_FILE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/zrn-sdk/zrnui/theme/theme.ini" CACHE FILEPATH "" FORCE)
endif()

add_subdirectory(../third_party/zrn-sdk/zrnui zrnui_build EXCLUDE_FROM_ALL)

find_package(PkgConfig REQUIRED)
pkg_check_modules(PNG REQUIRED IMPORTED_TARGET libpng)

set(ZT_CORE_SOURCES
    src/zrn_main.c
    src/zrn_ui.c
    src/fstab.c
    src/ops.c
    src/os_mgr.c
    src/rescue.c
)

if(ZT_BUILD_ARM64)
    pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
    target_compile_options(zrnui PRIVATE -ffunction-sections -fdata-sections)

    add_executable(ztrecovery-arm64
        ${ZT_CORE_SOURCES}
        src/backend_fbdev.c
    )
    target_include_directories(ztrecovery-arm64 PRIVATE src)
    target_compile_definitions(ztrecovery-arm64 PRIVATE
        _GNU_SOURCE
        ZT_FONT_DIR="/res/ztrecovery/fonts"
        ZT_THEME_FILE="/res/ztrecovery/theme.ini"
    )
    target_compile_options(ztrecovery-arm64 PRIVATE -O2 -pthread -Wall -Wextra -Wno-unused-parameter -ffunction-sections -fdata-sections)
    target_link_options(ztrecovery-arm64 PRIVATE -static -pthread -Wl,--gc-sections)
    target_link_libraries(ztrecovery-arm64 PRIVATE
        zrnui::zrnui
        PkgConfig::FREETYPE
        PkgConfig::PNG
        "-L${ZT_AARCH64_SYSROOT}/lib"
        "-lpng16"
        "-lfreetype"
        "-lz"
        m
    )
else()
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)

    add_executable(ztrecovery-sim
        ${ZT_CORE_SOURCES}
        src/backend_sdl.c
    )
    target_include_directories(ztrecovery-sim PRIVATE src)
    target_compile_definitions(ztrecovery-sim PRIVATE
        ZT_SIM
        _GNU_SOURCE
        ZT_FONT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../third_party/zrn-sdk/zrnui/fonts/selawik"
        ZT_THEME_FILE="${CMAKE_CURRENT_SOURCE_DIR}/../third_party/zrn-sdk/zrnui/theme/theme.ini"
    )
    target_compile_options(ztrecovery-sim PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(ztrecovery-sim PRIVATE
        zrnui::zrnui
        PkgConfig::SDL2
        PkgConfig::PNG
        pthread
        m
    )
endif()

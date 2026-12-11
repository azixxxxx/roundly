cmake_minimum_required(VERSION 3.24)
project(RoundlyProbes LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Locate Windows SDK cppwinrt directory explicitly because vcvars64 does not always add it to INCLUDE
if(DEFINED ENV{WindowsSdkDir} AND DEFINED ENV{WindowsSDKVersion})
    file(TO_CMAKE_PATH "$ENV{WindowsSdkDir}Include/$ENV{WindowsSDKVersion}" WINSDK_INC_RAW)
    string(REGEX REPLACE "/+$" "" WINSDK_INC "${WINSDK_INC_RAW}")
endif()
if(NOT EXISTS "${WINSDK_INC}/cppwinrt/winrt/base.h")
    set(WINSDK_INC "C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0")
endif()

message(STATUS "Using Windows SDK Include root: ${WINSDK_INC}")
include_directories(SYSTEM "${WINSDK_INC}/cppwinrt")
include_directories("${CMAKE_CURRENT_SOURCE_DIR}/common")

add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A000010
)

add_compile_options(/EHsc /permissive- /bigobj /W4 /utf-8 /Zc:__cplusplus)

# 1. RoundlyTapProbe.dll (Read-only XAML Diagnostics TAP injected into explorer.exe)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tap_probe/RoundlyTapProbe.cpp")
    add_library(RoundlyTapProbe SHARED
        tap_probe/RoundlyTapProbe.cpp
        tap_probe/RoundlyTapProbe.def
    )
    target_link_libraries(RoundlyTapProbe PRIVATE
        windowsapp.lib
        ole32.lib
        oleaut32.lib
        uuid.lib
        user32.lib
    )
endif()

# 2. tap_probe_host.exe
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tap_probe/tap_probe_host.cpp")
    add_executable(tap_probe_host
        tap_probe/tap_probe_host.cpp
    )
    target_link_libraries(tap_probe_host PRIVATE
        ole32.lib
        uuid.lib
        user32.lib
    )
endif()

# 3. gfx_probe.exe
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/gfx_probe/gfx_probe.cpp")
    add_executable(gfx_probe
        gfx_probe/gfx_probe.cpp
    )
    target_link_libraries(gfx_probe PRIVATE
        windowsapp.lib
        d3d11.lib
        dxgi.lib
        d2d1.lib
        dcomp.lib
        d3dcompiler.lib
        ole32.lib
        uuid.lib
        user32.lib
        gdi32.lib
        dwmapi.lib
        coremessaging.lib
    )
endif()

# 4. rgn_probe.exe
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/rgn_probe/rgn_probe.cpp")
    add_executable(rgn_probe
        rgn_probe/rgn_probe.cpp
    )
    target_link_libraries(rgn_probe PRIVATE
        windowsapp.lib
        d3d11.lib
        dxgi.lib
        d2d1.lib
        dcomp.lib
        ole32.lib
        uuid.lib
        user32.lib
        gdi32.lib
        dwmapi.lib
        shell32.lib
        coremessaging.lib
    )
endif()

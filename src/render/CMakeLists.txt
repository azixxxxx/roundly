# Generate embedded HLSL fallback + precompiled VS/PS bytecode from a single HLSL source (v1.2 B)
set(ROUNDLY_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/roundly_glass.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ROUNDLY_SHADER_SRC}")

find_program(ROUNDLY_FXC NAMES fxc.exe
    HINTS
        "$ENV{WindowsSdkVerBinPath}x64"
        "$ENV{WindowsSdkDir}bin/$ENV{WindowsSDKVersion}x64"
        "C:/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64"
)
if(NOT ROUNDLY_FXC)
    message(FATAL_ERROR "fxc.exe not found (required for build-time VS/PS precompilation; Release must not load D3DCompiler)")
endif()

set(ROUNDLY_EMBEDDED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${ROUNDLY_EMBEDDED_DIR}")
set(ROUNDLY_VS_CSO "${ROUNDLY_EMBEDDED_DIR}/roundly_glass_vs.cso")
set(ROUNDLY_PS_CSO "${ROUNDLY_EMBEDDED_DIR}/roundly_glass_ps.cso")

execute_process(
    COMMAND "${ROUNDLY_FXC}" /nologo /T vs_5_0 /E VSMain /O3 /WX /Fo "${ROUNDLY_VS_CSO}" "${ROUNDLY_SHADER_SRC}"
    RESULT_VARIABLE _fxc_vs_rc
    OUTPUT_VARIABLE _fxc_vs_out
    ERROR_VARIABLE _fxc_vs_err)
if(NOT _fxc_vs_rc EQUAL 0)
    message(FATAL_ERROR "fxc VS compilation failed (${_fxc_vs_rc}): ${_fxc_vs_out} ${_fxc_vs_err}")
endif()
execute_process(
    COMMAND "${ROUNDLY_FXC}" /nologo /T ps_5_0 /E PSMain /O3 /WX /Fo "${ROUNDLY_PS_CSO}" "${ROUNDLY_SHADER_SRC}"
    RESULT_VARIABLE _fxc_ps_rc
    OUTPUT_VARIABLE _fxc_ps_out
    ERROR_VARIABLE _fxc_ps_err)
if(NOT _fxc_ps_rc EQUAL 0)
    message(FATAL_ERROR "fxc PS compilation failed (${_fxc_ps_rc}): ${_fxc_ps_out} ${_fxc_ps_err}")
endif()

file(READ "${ROUNDLY_SHADER_SRC}" ROUNDLY_SHADER_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "static_cast<char>(0x\\1)," ROUNDLY_SHADER_BYTES "${ROUNDLY_SHADER_HEX}")

file(READ "${ROUNDLY_VS_CSO}" ROUNDLY_VS_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," ROUNDLY_VS_BYTES "${ROUNDLY_VS_HEX}")

file(READ "${ROUNDLY_PS_CSO}" ROUNDLY_PS_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," ROUNDLY_PS_BYTES "${ROUNDLY_PS_HEX}")

set(ROUNDLY_EMBEDDED_HDR "${ROUNDLY_EMBEDDED_DIR}/roundly_glass_embedded.h")
set(ROUNDLY_EMBEDDED_CONTENT "#pragma once\n#include <cstdint>\n\nnamespace roundly::render {\n\ninline constexpr const char kEmbeddedRoundlyGlassHlsl[] = {\n${ROUNDLY_SHADER_BYTES}0\n};\n\ninline constexpr const uint8_t kEmbeddedRoundlyGlassVsBytecode[] = {\n${ROUNDLY_VS_BYTES}0\n};\n\ninline constexpr const uint8_t kEmbeddedRoundlyGlassPsBytecode[] = {\n${ROUNDLY_PS_BYTES}0\n};\n\n} // namespace roundly::render\n")

set(_prev_embedded "")
if(EXISTS "${ROUNDLY_EMBEDDED_HDR}")
    file(READ "${ROUNDLY_EMBEDDED_HDR}" _prev_embedded)
endif()
if(NOT _prev_embedded STREQUAL ROUNDLY_EMBEDDED_CONTENT)
    file(WRITE "${ROUNDLY_EMBEDDED_HDR}" "${ROUNDLY_EMBEDDED_CONTENT}")
endif()

# Shared internal static library for render core, worker, and tests
add_library(roundly_render_lib STATIC
    wallpaper_baker.h
    wallpaper_baker.cpp
    glass_renderer.h
    glass_renderer.cpp
    "${ROUNDLY_EMBEDDED_HDR}"
)
target_include_directories(roundly_render_lib PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${ROUNDLY_EMBEDDED_DIR}"
)
target_link_libraries(roundly_render_lib PUBLIC
    roundly_shared
    d3d11.lib
    dxgi.lib
    windowscodecs.lib
    ole32.lib
    uuid.lib
    user32.lib
)
# Release builds use build-time precompiled VS/PS bytecode and never load D3DCompiler at startup.
# Debug builds keep optional HLSL hot-reload compilation; tests link d3dcompiler for D3DReflect.
target_link_libraries(roundly_render_lib PUBLIC
    $<$<NOT:$<CONFIG:Release>>:d3dcompiler.lib>
)

# 1. roundly_render_core.dll (exports C ABI from roundly_render_api.h)
add_library(roundly_render_core SHARED
    render_core.cpp
)
target_compile_definitions(roundly_render_core PRIVATE
    ROUNDLY_RENDER_CORE_EXPORTS
)
target_link_libraries(roundly_render_core
    PRIVATE roundly_render_lib
    PUBLIC roundly_shared
)
add_custom_command(TARGET roundly_render_core POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:roundly_render_core>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ROUNDLY_SHADER_SRC}"
        "$<TARGET_FILE_DIR:roundly_render_core>/shaders/roundly_glass.hlsl"
    COMMENT "Copying roundly_glass.hlsl next to roundly_render_core.dll"
)

# 2. roundly_render.exe (out-of-process cross-process DComp render worker)
add_executable(roundly_render
    render_worker_main.cpp
)
target_link_libraries(roundly_render PRIVATE
    roundly_render_lib
    roundly_log
    windowsapp.lib
    dcomp.lib
    dwmapi.lib
    advapi32.lib
)
add_custom_command(TARGET roundly_render POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:roundly_render>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${ROUNDLY_SHADER_SRC}"
        "$<TARGET_FILE_DIR:roundly_render>/shaders/roundly_glass.hlsl"
    COMMENT "Copying roundly_glass.hlsl next to roundly_render.exe"
)

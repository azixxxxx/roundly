# Generate embedded HLSL fallback header from shaders/roundly_glass.hlsl (single source of truth)
set(ROUNDLY_SHADER_SRC "${CMAKE_CURRENT_SOURCE_DIR}/shaders/roundly_glass.hlsl")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ROUNDLY_SHADER_SRC}")

file(READ "${ROUNDLY_SHADER_SRC}" ROUNDLY_SHADER_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "static_cast<char>(0x\\1)," ROUNDLY_SHADER_BYTES "${ROUNDLY_SHADER_HEX}")
set(ROUNDLY_EMBEDDED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(ROUNDLY_EMBEDDED_HDR "${ROUNDLY_EMBEDDED_DIR}/roundly_glass_embedded.h")
set(ROUNDLY_EMBEDDED_CONTENT "#pragma once\n\nnamespace roundly::render {\n\ninline constexpr const char kEmbeddedRoundlyGlassHlsl[] = {\n${ROUNDLY_SHADER_BYTES}0\n};\n\n} // namespace roundly::render\n")

set(_prev_embedded "")
if(EXISTS "${ROUNDLY_EMBEDDED_HDR}")
    file(READ "${ROUNDLY_EMBEDDED_HDR}" _prev_embedded)
endif()
if(NOT _prev_embedded STREQUAL ROUNDLY_EMBEDDED_CONTENT)
    file(MAKE_DIRECTORY "${ROUNDLY_EMBEDDED_DIR}")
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
    d3dcompiler.lib
    windowscodecs.lib
    ole32.lib
    uuid.lib
    user32.lib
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

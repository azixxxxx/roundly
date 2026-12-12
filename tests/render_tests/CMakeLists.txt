add_executable(roundly_render_tests
    render_tests.cpp
)

add_dependencies(roundly_render_tests roundly_render)

target_link_libraries(roundly_render_tests PRIVATE
    roundly_render_core
    roundly_render_lib
    roundly_shared
    d3dcompiler
)

target_compile_definitions(roundly_render_tests PRIVATE
    ROUNDLY_SOURCE_DIR=L"${CMAKE_SOURCE_DIR}"
    ROUNDLY_RENDER_EXE_PATH=L"$<TARGET_FILE:roundly_render>"
)

add_custom_command(TARGET roundly_render_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:roundly_render_core>"
        "$<TARGET_FILE_DIR:roundly_render_tests>/$<TARGET_FILE_NAME:roundly_render_core>"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:roundly_render_tests>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/src/render/shaders/roundly_glass.hlsl"
        "$<TARGET_FILE_DIR:roundly_render_tests>/shaders/roundly_glass.hlsl"
    COMMENT "Copying roundly_render_core.dll and roundly_glass.hlsl next to roundly_render_tests.exe"
)

add_test(NAME roundly_render_tests COMMAND roundly_render_tests)

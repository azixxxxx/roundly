add_executable(roundly_render_tests
    render_tests.cpp
)
target_link_libraries(roundly_render_tests PRIVATE
    roundly_render_core
    roundly_render_lib
    roundly_shared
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

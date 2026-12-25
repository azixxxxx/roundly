add_executable(roundly_tap_tests
    tap_tests.cpp
)

target_link_libraries(roundly_tap_tests PRIVATE
    roundly_tap_core
    roundly_shared
    windowsapp.lib
    d2d1.lib
    gdi32.lib
    user32.lib
    ole32.lib
    oleaut32.lib
    uuid.lib
    coremessaging.lib
)

target_include_directories(roundly_tap_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src/tap
    ${CMAKE_SOURCE_DIR}/src/shared
    ${CMAKE_SOURCE_DIR}/src/render
)

add_test(NAME roundly_tap_tests COMMAND roundly_tap_tests)

add_executable(roundly_dock_polish_tests
    dock_polish_tests.cpp
)

target_link_libraries(roundly_dock_polish_tests PRIVATE
    roundly_tap_core
    roundly_shared
    windowsapp.lib
    d2d1.lib
    gdi32.lib
    user32.lib
    ole32.lib
    oleaut32.lib
    uuid.lib
    coremessaging.lib
)

target_include_directories(roundly_dock_polish_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src/tap
    ${CMAKE_SOURCE_DIR}/src/shared
)

if(MSVC)
    target_compile_options(roundly_dock_polish_tests PRIVATE
        /W4
        /WX
        /permissive-
        /utf-8
    )
endif()

add_test(NAME roundly_dock_polish_tests COMMAND roundly_dock_polish_tests)

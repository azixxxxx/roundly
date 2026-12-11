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

add_test(NAME roundly_tap_tests COMMAND roundly_tap_tests)

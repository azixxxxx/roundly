add_executable(roundly_daemon_tests
    daemon_tests.cpp
)

add_dependencies(roundly_daemon_tests roundlyd)

target_link_libraries(roundly_daemon_tests PRIVATE
    roundly_daemon_core
    advapi32
)

target_compile_definitions(roundly_daemon_tests PRIVATE
    ROUNDLY_SOURCE_DIR=L"${CMAKE_SOURCE_DIR}"
    ROUNDLYD_EXE_PATH=L"$<TARGET_FILE:roundlyd>"
)

add_test(NAME roundly_daemon_tests COMMAND roundly_daemon_tests)

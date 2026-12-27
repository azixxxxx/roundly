add_executable(roundly_daemon_tests
    daemon_tests.cpp
)

add_dependencies(roundly_daemon_tests roundlyd)

target_link_libraries(roundly_daemon_tests PRIVATE
    roundly_daemon_core
    advapi32
)

target_include_directories(roundly_daemon_tests PRIVATE
    "${CMAKE_SOURCE_DIR}/src/render"
)

target_compile_definitions(roundly_daemon_tests PRIVATE
    ROUNDLY_SOURCE_DIR=L"${CMAKE_SOURCE_DIR}"
    ROUNDLYD_EXE_PATH=L"$<TARGET_FILE:roundlyd>"
)

add_test(NAME roundly_daemon_tests COMMAND roundly_daemon_tests)

add_executable(roundly_durability_tests
    ga1_durability_tests.cpp
)

target_link_libraries(roundly_durability_tests PRIVATE
    roundly_daemon_core
    advapi32
)

add_test(NAME roundly_durability_tests COMMAND roundly_durability_tests)

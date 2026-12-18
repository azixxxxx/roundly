add_executable(roundly_contracts_tests
    contracts_tests.cpp
)

target_include_directories(roundly_contracts_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/src/shared
)

if(MSVC)
    target_compile_options(roundly_contracts_tests PRIVATE
        /std:c++20
        /W4
        /WX
        /permissive-
        /utf-8
    )
endif()

target_compile_definitions(roundly_contracts_tests PRIVATE
    ROUNDLY_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

add_test(NAME roundly_contracts_tests COMMAND roundly_contracts_tests)

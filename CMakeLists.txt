cmake_minimum_required(VERSION 3.24)
project(Roundly LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_TESTING "Build Roundly unit and integration tests" ON)

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" ROUNDLY_VERSION_RAW)
string(STRIP "${ROUNDLY_VERSION_RAW}" ROUNDLY_VERSION_STR)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")

# Locate Windows SDK cppwinrt directory explicitly because vcvars64 does not always add it to INCLUDE
if(DEFINED ENV{WindowsSdkDir} AND DEFINED ENV{WindowsSDKVersion})
    file(TO_CMAKE_PATH "$ENV{WindowsSdkDir}Include/$ENV{WindowsSDKVersion}" WINSDK_INC_RAW)
    string(REGEX REPLACE "/+$" "" WINSDK_INC "${WINSDK_INC_RAW}")
endif()
if(NOT EXISTS "${WINSDK_INC}/cppwinrt/winrt/base.h")
    set(WINSDK_INC "C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0")
endif()

message(STATUS "Roundly ${ROUNDLY_VERSION_STR} using Windows SDK Include root: ${WINSDK_INC}")
include_directories(SYSTEM "${WINSDK_INC}/cppwinrt")

add_compile_definitions(
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A000010
    ROUNDLY_VERSION_STR="${ROUNDLY_VERSION_STR}"
    ROUNDLY_VERSION_WSTR=L"${ROUNDLY_VERSION_STR}"
)

add_compile_options(/EHsc /permissive- /bigobj /W4 /utf-8 /Zc:__cplusplus /guard:cf /Zi)
if(MSVC)
    add_link_options(/GUARD:CF /DYNAMICBASE /HIGHENTROPYVA /DEBUG:FULL)
    if(NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "ARM64")
        add_link_options(/CETCOMPAT)
    endif()
endif()

add_library(roundly_shared INTERFACE)
target_include_directories(roundly_shared INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/shared"
)

add_library(roundly_log STATIC
    src/shared/roundly_log.h
    src/shared/roundly_log.cpp
)
target_link_libraries(roundly_log PUBLIC
    roundly_shared
    shell32.lib
    ole32.lib
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/render/CMakeLists.txt")
    add_subdirectory(src/render)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/tap/CMakeLists.txt")
    add_subdirectory(src/tap)
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/daemon/CMakeLists.txt")
    add_subdirectory(src/daemon)
endif()

if(BUILD_TESTING)
    enable_testing()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/render_tests/CMakeLists.txt")
        add_subdirectory(tests/render_tests)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/tap_tests/CMakeLists.txt")
        add_subdirectory(tests/tap_tests)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/daemon_tests/CMakeLists.txt")
        add_subdirectory(tests/daemon_tests)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/contracts_tests/CMakeLists.txt")
        add_subdirectory(tests/contracts_tests)
    endif()
endif()

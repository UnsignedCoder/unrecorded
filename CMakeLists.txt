cmake_minimum_required(VERSION 3.28)

project(ytm_desktop
        VERSION 1.0.2
        DESCRIPTION "Unrecorded: a lightweight native desktop client for YouTube Music"
        LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(YTM_BUILD_TESTS "Build engine unit tests" ON)
option(YTM_BUILD_APP   "Build the Qt Quick application (needs Qt 6)" ON)
option(YTM_BUILD_CLI   "Build ytm-cli" ON)
# Release builds (tools/package.ps1, .github/workflows/release.yml) show the plain version;
# everything else shows "<version>-dev+<git short SHA>" (9.10.5).
option(YTM_RELEASE_BUILD "Stamp the plain version, without the -dev+<sha> suffix" OFF)
# Android toolchain smoke test (ROADMAP 14.0): a minimal Qt Quick APK, no engine.
option(YTM_BUILD_ANDROID_HELLO "Build the app-android-hello APK (Android presets only)" OFF)
option(YTM_BUILD_ANDROID_APP "Build the Unrecorded APK (Android presets only)" ON)

# Shared warning/conformance flags for every first-party target.
add_library(ytm_compile_options INTERFACE)
if (MSVC)
    target_compile_options(ytm_compile_options INTERFACE
            /W4 /permissive- /utf-8
            /Zc:preprocessor      # standard __VA_OPT__ for YTM_LOG
            /Zc:__cplusplus
            /EHsc)
    target_compile_definitions(ytm_compile_options INTERFACE
            WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)
else ()
    target_compile_options(ytm_compile_options INTERFACE -Wall -Wextra -Wpedantic)
endif ()
# Includes are written from the repo root: #include "engine/Public/Core/Logger.h"
target_include_directories(ytm_compile_options INTERFACE ${PROJECT_SOURCE_DIR})

configure_file(engine/Public/Core/Version.h.in ${PROJECT_BINARY_DIR}/generated/engine/Public/Core/Version.h @ONLY)

# Before the subdirectories: cli/ adds its emulator tests on Android (14.1.9).
if (YTM_BUILD_TESTS OR ANDROID)
    enable_testing()
endif ()

add_subdirectory(engine)
add_subdirectory(jsbox)
add_subdirectory(mcp-shim)
add_subdirectory(tools/drift-meter)

if (YTM_BUILD_CLI)
    add_subdirectory(cli)
endif ()

if (YTM_BUILD_TESTS)
    add_subdirectory(tests)
endif ()

# The Android APK uses the same UI module (ytm_ui) for the phone shell (ADR-0326); app/CMakeLists
# builds only that module there.
if (YTM_BUILD_APP OR (ANDROID AND YTM_BUILD_ANDROID_APP))
    add_subdirectory(app)
endif ()

if (ANDROID AND YTM_BUILD_ANDROID_HELLO)
    add_subdirectory(tools/android-hello)
endif ()
# The Android app (ROADMAP 14.2): libytm_engine.so, the Qt UI library and the APK (the option is
# declared above, before app/).
if (ANDROID AND YTM_BUILD_ANDROID_APP)
    add_subdirectory(app/android)
endif ()
if (ANDROID)
    # The native test binary for tools/android/adb-run.ps1 (ROADMAP 14.0.5). enable_testing() is
    # called above, in the top directory, so ctest finds the tests.
    add_subdirectory(tools/android/smoke)
endif ()

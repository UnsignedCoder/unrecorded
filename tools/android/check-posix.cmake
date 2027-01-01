# NDK compile check for the engine's POSIX and Android platform files (Phase 14.1, ADR-0251).
#
# Runs the NDK's clang in -fsyntax-only mode for aarch64-linux-android on every file in
# engine/PlatformSources.cmake (the POSIX and Android lists) plus the portable core files those
# seams serve. No vcpkg packages are needed, so it runs on a Windows desktop with only the NDK.
#
#   cmake -DNDK=<path to the NDK> -P tools/android/check-posix.cmake
#
# NDK defaults to $ANDROID_NDK_ROOT, then the newest folder under
# %LOCALAPPDATA%/Android/Sdk/ndk. Warnings use the Android flag set from docs/PLATFORM_ANDROID.md
# and fail the check (-Werror), matching the desktop's warnings-as-errors.

cmake_minimum_required(VERSION 3.25)

get_filename_component(REPO ${CMAKE_CURRENT_LIST_DIR}/../.. ABSOLUTE)
set(API 30) # minSdk 30 (ADR-0260)

if (NOT NDK)
    if (DEFINED ENV{ANDROID_NDK_ROOT})
        set(NDK $ENV{ANDROID_NDK_ROOT})
    elseif (DEFINED ENV{LOCALAPPDATA})
        file(GLOB _ndks LIST_DIRECTORIES true "$ENV{LOCALAPPDATA}/Android/Sdk/ndk/*")
        list(SORT _ndks COMPARE NATURAL ORDER DESCENDING)
        list(GET _ndks 0 NDK)
    endif ()
endif ()
file(TO_CMAKE_PATH "${NDK}" NDK)
if (CMAKE_HOST_WIN32)
    set(CLANG ${NDK}/toolchains/llvm/prebuilt/windows-x86_64/bin/clang++.exe)
elseif (CMAKE_HOST_APPLE)
    set(CLANG ${NDK}/toolchains/llvm/prebuilt/darwin-x86_64/bin/clang++)
else ()
    set(CLANG ${NDK}/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++)
endif ()
if (NOT EXISTS ${CLANG})
    message(FATAL_ERROR "NDK clang not found at ${CLANG}; pass -DNDK=<path to the NDK>")
endif ()

# The seam lists, exactly as the engine build sees them.
set(ANDROID TRUE)
include(${REPO}/engine/PlatformSources.cmake)

# Portable files that sit on top of the seams and must build for Android unchanged.
set(PORTABLE
        Private/Core/SafeFs.cpp
        Private/Core/AtomicFile.cpp
        Private/Core/Paths.cpp
        Private/Core/ProcessHardening.cpp
        Private/Core/Logger.cpp
        Private/Core/LogCategories.cpp
        Private/Core/Result.cpp
        Private/Net/NetworkMonitor.cpp
        Private/Migration/Pkce.cpp)
# Portable files that need vcpkg headers (curl): checked like YTM_ENGINE_SEAM_SOURCES_POSIX_DEPS.
set(PORTABLE_DEPS
        Private/Jam/CurlJamTransport.cpp)
list(APPEND PORTABLE ${PORTABLE_DEPS})

# Header-only seams, checked as C++ translation units (paths relative to the repo).
set(HEADERS
        engine/Public/Api/IAndroidHost.h
        tests/engine/Api/FakeAndroidHost.h)

set(FILES ${PORTABLE} ${YTM_ENGINE_SEAM_SOURCES_POSIX} ${YTM_ENGINE_SEAM_SOURCES_ANDROID})
list(REMOVE_DUPLICATES FILES)
# Files that need vcpkg headers (OpenSSL, nlohmann-json) are checked only with the Android
# vcpkg include folder: -DDEPS_INCLUDE=<dir>, else build/android-debug's own tree if present.
if (NOT DEPS_INCLUDE AND EXISTS ${REPO}/build/android-debug/vcpkg_installed/arm64-android-ytm/include)
    set(DEPS_INCLUDE ${REPO}/build/android-debug/vcpkg_installed/arm64-android-ytm/include)
endif ()
if (NOT DEPS_INCLUDE)
    foreach (_skip IN LISTS YTM_ENGINE_SEAM_SOURCES_POSIX_DEPS YTM_ENGINE_SEAM_SOURCES_ANDROID_DEPS PORTABLE_DEPS)
        list(REMOVE_ITEM FILES ${_skip})
        message(STATUS "skip  engine/${_skip} (no Android vcpkg headers; pass -DDEPS_INCLUDE)")
    endforeach ()
endif ()
list(TRANSFORM FILES PREPEND engine/)
list(APPEND FILES ${HEADERS})
# The shared crypto known-answer suite and its framework-free runner (14.1.2): they include
# OpenSSL headers, so they need the vcpkg include folder too.
if (DEPS_INCLUDE)
    list(APPEND FILES tests/engine/Crypto/CryptoVectors.cpp tests/engine/Crypto/CryptoVectorsMain.cpp)
endif ()

set(FLAGS --target=aarch64-linux-android${API} -std=c++23 -fsyntax-only -I${REPO}
        -Wall -Wextra -Wshadow -Wconversion -Wno-sign-conversion -Werror)
if (DEPS_INCLUDE)
    list(APPEND FLAGS -isystem ${DEPS_INCLUDE})
endif ()

set(FAILED 0)
foreach (_file IN LISTS FILES)
    set(_lang)
    if (_file MATCHES "\\.h$")
        set(_lang -x c++ -Wno-pragma-once-outside-header)
    endif ()
    execute_process(COMMAND ${CLANG} ${FLAGS} ${_lang} ${REPO}/${_file}
            RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
    if (_result EQUAL 0)
        message(STATUS "ok    ${_file}")
    else ()
        message(STATUS "FAIL  ${_file}\n${_out}")
        math(EXPR FAILED "${FAILED} + 1")
    endif ()
endforeach ()

list(LENGTH FILES _count)
if (FAILED GREATER 0)
    message(FATAL_ERROR "${FAILED} of ${_count} files failed the Android compile check")
endif ()
message(STATUS "All ${_count} files pass the Android (aarch64, API ${API}) compile check")

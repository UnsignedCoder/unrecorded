# Per-platform halves of the portable engine classes (ADR-0251): one public header, one .cpp per
# platform. Paths are relative to engine/. Included by engine/CMakeLists.txt and by the NDK
# compile check (tools/android/check-posix.cmake), so the two can't drift apart.
#
# YTM_ENGINE_SEAM_SOURCES_WIN      Windows halves.
# YTM_ENGINE_SEAM_SOURCES_POSIX    POSIX halves (Linux, Android, macOS), real implementations or
#                                  explicit "not on this platform" errors.
# YTM_ENGINE_SEAM_SOURCES_ANDROID  Android-only halves; each replaces the POSIX file of the same name.
#
# A class with only a Windows file so far (SecretProtector: Keystore through IAndroidHost in
# 14.1.2) has no POSIX entry yet; ANDROID_PORTABILITY.md tracks which.

set(YTM_ENGINE_SEAM_SOURCES_WIN
        Private/Platform/Win/SafeFs.cpp
        Private/Platform/Win/LogSink.cpp
        Private/Platform/Win/Paths.cpp
        Private/Platform/Win/ProcessHardening.cpp
        Private/Platform/Win/SecretProtector.cpp
        Private/Platform/Win/NetworkMonitor.cpp
        Private/Platform/Win/SecureMemory.cpp)

set(YTM_ENGINE_SEAM_SOURCES_POSIX
        Private/Platform/Posix/SafeFs.cpp
        Private/Platform/Posix/LogSink.cpp
        Private/Platform/Posix/Paths.cpp
        Private/Platform/Posix/ProcessHardening.cpp
        Private/Platform/Posix/NetworkMonitor.cpp
        Private/Platform/Posix/SecureMemory.cpp)

set(YTM_ENGINE_SEAM_SOURCES_ANDROID
        Private/Platform/Android/LogSink.cpp)

# The list for the platform being built: Android files replace their POSIX namesakes.
if (WIN32)
    set(YTM_ENGINE_SEAM_SOURCES ${YTM_ENGINE_SEAM_SOURCES_WIN})
else ()
    set(YTM_ENGINE_SEAM_SOURCES ${YTM_ENGINE_SEAM_SOURCES_POSIX})
    if (ANDROID)
        foreach (_ytmAndroidSource IN LISTS YTM_ENGINE_SEAM_SOURCES_ANDROID)
            get_filename_component(_ytmName ${_ytmAndroidSource} NAME)
            list(REMOVE_ITEM YTM_ENGINE_SEAM_SOURCES Private/Platform/Posix/${_ytmName})
            list(APPEND YTM_ENGINE_SEAM_SOURCES ${_ytmAndroidSource})
        endforeach ()
    endif ()
endif ()

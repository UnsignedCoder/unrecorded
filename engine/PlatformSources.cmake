# Per-platform halves of the portable engine classes (ADR-0251): one public header, one .cpp per
# platform. Paths are relative to engine/. Included by engine/CMakeLists.txt and by the NDK
# compile check (tools/android/check-posix.cmake), so the two can't drift apart.
#
# YTM_ENGINE_SEAM_SOURCES_WIN      Windows halves.
# YTM_ENGINE_SEAM_SOURCES_POSIX    POSIX halves (Linux, Android, macOS), real implementations or
#                                  explicit "not on this platform" errors.
# YTM_ENGINE_SEAM_SOURCES_ANDROID  Android-only halves; each replaces the POSIX file of the same name.
#
# A POSIX file that is a stub says so at its top; ANDROID_PORTABILITY.md "Port status" tracks which.

set(YTM_ENGINE_SEAM_SOURCES_WIN
        Private/Platform/Win/SafeFs.cpp
        Private/Platform/Win/LogSink.cpp
        Private/Platform/Win/Paths.cpp
        Private/Platform/Win/ProcessHardening.cpp
        Private/Platform/Win/SecretProtector.cpp
        Private/Platform/Win/NetworkMonitor.cpp
        Private/Platform/Win/SecureMemory.cpp
        Private/Platform/Win/LocalTime.cpp
        Private/Platform/Win/SearchNormalise.cpp
        Private/Platform/Win/Hash.cpp
        Private/Platform/Win/AesGcm.cpp
        Private/Platform/Win/LoginWindow.cpp
        Private/Platform/Win/JsSandbox.cpp
        Private/Platform/Win/FallbackBackend.cpp
        Private/Platform/Win/WinHttpJamTransport.cpp
        Private/Platform/Win/OAuthLoopback.cpp
        Private/Platform/Win/MfDecoder.cpp
        Private/Platform/Win/SystemProxy.cpp
        Private/Platform/Win/OperatingSystem.cpp)

# POSIX halves whose headers need vcpkg packages: Hash and AesGcm use OpenSSL libcrypto
# (ADR-0248; the target links OpenSSL::Crypto), SearchNormalise goes through Utf8procFold
# (utf8proc, 14.1.4), and the others reach nlohmann-json through their public headers. The NDK
# quick check compiles them only when given the Android vcpkg headers.
set(YTM_ENGINE_SEAM_SOURCES_POSIX_DEPS
        Private/Platform/Posix/Hash.cpp
        Private/Platform/Posix/AesGcm.cpp
        Private/Platform/Posix/SearchNormalise.cpp
        Private/Library/Utf8procFold.cpp
        Private/Platform/Posix/LoginWindow.cpp
        Private/Platform/Posix/FallbackBackend.cpp)

set(YTM_ENGINE_SEAM_SOURCES_POSIX
        Private/Platform/Posix/SafeFs.cpp
        Private/Platform/Posix/LogSink.cpp
        Private/Platform/Posix/Paths.cpp
        Private/Platform/Posix/ProcessHardening.cpp
        Private/Platform/Posix/NetworkMonitor.cpp
        Private/Platform/Posix/SecureMemory.cpp
        Private/Platform/Posix/LocalTime.cpp
        Private/Platform/Posix/SecretProtector.cpp
        Private/Platform/Posix/JsSandbox.cpp
        Private/Platform/Posix/JamTransport.cpp
        Private/Platform/Posix/OAuthLoopback.cpp
        Private/Platform/Posix/AudioDecoder.cpp
        Private/Platform/Posix/SystemProxy.cpp
        Private/Platform/Posix/OperatingSystem.cpp
        ${YTM_ENGINE_SEAM_SOURCES_POSIX_DEPS})

set(YTM_ENGINE_SEAM_SOURCES_ANDROID
        Private/Platform/Android/LogSink.cpp
        Private/Platform/Android/AudioDecoder.cpp
        Private/Platform/Android/OperatingSystem.cpp
        Private/Platform/Android/LoginWindow.cpp
        Private/Platform/Android/FallbackBackend.cpp
        Private/Platform/Android/JsSandbox.cpp)

# Android halves that reach nlohmann-json (the NDK quick check needs the vcpkg headers for them).
set(YTM_ENGINE_SEAM_SOURCES_ANDROID_DEPS
        Private/Platform/Android/JsSandbox.cpp)

# POSIX halves Android leaves out with their module (ADR-0262, 14.1.8): the OAuth loopback
# listener belongs to the Spotify migration, which engine/CMakeLists.txt compiles out there.
set(YTM_ENGINE_SEAM_SOURCES_ANDROID_DROPPED
        Private/Platform/Posix/OAuthLoopback.cpp)

# The list for the platform being built: Android files replace their POSIX namesakes.
if (WIN32)
    set(YTM_ENGINE_SEAM_SOURCES ${YTM_ENGINE_SEAM_SOURCES_WIN})
else ()
    set(YTM_ENGINE_SEAM_SOURCES ${YTM_ENGINE_SEAM_SOURCES_POSIX})
    if (ANDROID)
        list(REMOVE_ITEM YTM_ENGINE_SEAM_SOURCES ${YTM_ENGINE_SEAM_SOURCES_ANDROID_DROPPED})
        foreach (_ytmAndroidSource IN LISTS YTM_ENGINE_SEAM_SOURCES_ANDROID)
            get_filename_component(_ytmName ${_ytmAndroidSource} NAME)
            list(REMOVE_ITEM YTM_ENGINE_SEAM_SOURCES Private/Platform/Posix/${_ytmName})
            list(APPEND YTM_ENGINE_SEAM_SOURCES ${_ytmAndroidSource})
        endforeach ()
    endif ()
endif ()

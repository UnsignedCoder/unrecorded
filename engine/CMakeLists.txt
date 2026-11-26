# ytm_engine â€” the YouTube Music engine. Pure C++23, no Qt: shared by the Qt app (main)
# and the WebView2 web-shell (ui/web branch).

add_library(ytm_engine STATIC
        # --- Core ---
        Private/Core/Logger.cpp
        Private/Core/LogCategories.cpp
        Private/Core/Result.cpp
        Private/Core/Paths.cpp
        Private/Core/TaskPool.cpp
        Private/Core/RateLimiter.cpp
        Private/Core/Settings.cpp
        Private/Core/SchemaValidator.cpp
        Private/Core/Json.cpp
        Private/Core/ProcessHardening.cpp
        Private/Core/AtomicFile.cpp
        # --- Crypto ---
        Private/Crypto/Hash.cpp
        Private/Crypto/AesGcm.cpp
        # --- Cache ---
        Private/Cache/EncryptedFile.cpp
        Private/Cache/AudioCacheManager.cpp
        Private/Cache/OfflineDownloader.cpp
        Private/Cache/ThumbnailCache.cpp
        Private/Stream/CipherSolver.cpp
        Private/Stream/StreamResolver.cpp
        Private/Stream/StreamSource.cpp

        Private/Playback/NativeBackend.cpp
        Private/Playback/FallbackProtocol.cpp
        Private/Playback/BackendPolicy.cpp
        Private/Playback/PlaybackReporter.cpp
        Private/Playback/PlaybackController.cpp

        Private/Api/Engine.cpp
        # --- Net ---
        Private/Net/HttpClient.cpp
        # --- Auth ---
        Private/Auth/CookieJar.cpp
        Private/Auth/SapisidHash.cpp
        Private/Auth/CredentialStore.cpp
        # --- InnerTube ---
        Private/InnerTube/ContextBootstrap.cpp
        Private/InnerTube/InnerTubeClient.cpp
        Private/InnerTube/AccountManager.cpp
        Private/InnerTube/MusicApi.cpp
        Private/InnerTube/Parsers/Nav.cpp
        Private/InnerTube/Parsers/Renderers.cpp
        Private/InnerTube/Parsers/Pages.cpp
        # --- Audio ---
        Private/Audio/ByteSource.cpp
        Private/Audio/Mp4EditList.cpp
        Private/Audio/MiniaudioImpl.cpp
        Private/Audio/Player.cpp
        Private/Audio/RangeFetcher.cpp
        # --- History ---
        Private/History/HistoryRecorder.cpp
        # --- Queue ---
        Private/Queue/QueueModel.cpp
        # --- Library ---
        Private/Library/SearchEngine.cpp
        Private/Library/LibraryCache.cpp
        # --- Lyrics ---
        Private/Lyrics/LyricsText.cpp
        Private/Lyrics/LrcParser.cpp
        Private/Lyrics/LyricsSync.cpp
        Private/Lyrics/YtmTimedProvider.cpp
        Private/Lyrics/YtmPlainProvider.cpp
        Private/Lyrics/LrclibProvider.cpp
        Private/Lyrics/LyricsCache.cpp
        Private/Lyrics/LyricsOffsetStore.cpp
        Private/Lyrics/LyricsService.cpp
        # --- Model ---
        Private/Model/Models.cpp
        # --- DevTools ---
        Private/DevTools/FixtureScrubber.cpp
        # --- Jam (Phase 10.6) ---
        Private/Crypto/Ed25519.cpp
        Private/Jam/JamProtocol.cpp
        Private/Jam/ClockSync.cpp
        Private/Jam/SeqTracker.cpp
        Private/Jam/DriftController.cpp
        Private/Jam/JamIdentity.cpp
        Private/Jam/JamRoom.cpp
        Private/Jam/JamFollower.cpp
        Private/Jam/JamClient.cpp
        Private/Jam/JamLink.cpp
        Private/Jam/EngineJamPlayer.cpp
        Private/Jam/SimulatedJamPlayer.cpp
)

if (WIN32)
    target_sources(ytm_engine PRIVATE Private/Platform/Win/WinHttpJamTransport.cpp)
    target_sources(ytm_engine PRIVATE Private/Platform/Win/LoginWindow.cpp Private/Platform/Win/MfDecoder.cpp Private/Platform/Win/NetworkMonitor.cpp Private/Platform/Win/JsSandbox.cpp Private/Platform/Win/FallbackBackend.cpp Private/Platform/Win/WebView2Runtime.cpp Private/Platform/Win/CrashReporter.cpp)
    target_link_libraries(ytm_engine PRIVATE mfplat mfreadwrite mfuuid propsys)
    find_package(unofficial-webview2 CONFIG REQUIRED)
    target_link_libraries(ytm_engine PRIVATE unofficial::webview2::webview2)
endif ()

# Embed the metadata schema (single source of truth: Private/Library/metadata_schema.json).
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/Private/Library/metadata_schema.json YTM_METADATA_SCHEMA)
file(WRITE ${PROJECT_BINARY_DIR}/generated/generated/MetadataSchema.h
     "#pragma once\n// Generated from engine/Private/Library/metadata_schema.json\ninline constexpr const char* EmbeddedMetadataSchema = R\"schema(${YTM_METADATA_SCHEMA})schema\";\n")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Private/Library/metadata_schema.json)

# Embed the Jam protocol schemas (single source of truth: protocol/jam/schemas, ADR-0065) as
# byte arrays, so the client validates against exactly what the server loads, with no file access.
set(YTM_JAM_SCHEMA_HEADER "#pragma once
// Generated from protocol/jam/schemas by engine/CMakeLists.txt. Do not edit.
#include <string>
")
foreach (YTM_JAM_SCHEMA IN ITEMS common envelope events commands rest)
    set(YTM_JAM_SCHEMA_FILE ${PROJECT_SOURCE_DIR}/protocol/jam/schemas/${YTM_JAM_SCHEMA}.schema.json)
    file(READ ${YTM_JAM_SCHEMA_FILE} YTM_JAM_HEX HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," YTM_JAM_HEX "${YTM_JAM_HEX}")
    string(SUBSTRING ${YTM_JAM_SCHEMA} 0 1 YTM_JAM_FIRST)
    string(TOUPPER ${YTM_JAM_FIRST} YTM_JAM_FIRST)
    string(SUBSTRING ${YTM_JAM_SCHEMA} 1 -1 YTM_JAM_REST)
    string(APPEND YTM_JAM_SCHEMA_HEADER "inline std::string JamSchema${YTM_JAM_FIRST}${YTM_JAM_REST}() {
    static constexpr unsigned char Bytes[] = {${YTM_JAM_HEX}};
    return std::string(reinterpret_cast<const char*>(Bytes), sizeof(Bytes));
}
")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${YTM_JAM_SCHEMA_FILE})
endforeach ()
file(WRITE ${PROJECT_BINARY_DIR}/generated/generated/JamSchemas.h.tmp "${YTM_JAM_SCHEMA_HEADER}")
configure_file(${PROJECT_BINARY_DIR}/generated/generated/JamSchemas.h.tmp ${PROJECT_BINARY_DIR}/generated/generated/JamSchemas.h COPYONLY)

find_package(nlohmann_json CONFIG REQUIRED)
find_package(valijson CONFIG REQUIRED)
find_package(CURL REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
target_link_libraries(ytm_engine PRIVATE unofficial::sqlite3::sqlite3)
find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h REQUIRED)
target_include_directories(ytm_engine SYSTEM PRIVATE ${MINIAUDIO_INCLUDE_DIR})

target_include_directories(ytm_engine PUBLIC ${PROJECT_BINARY_DIR}/generated)
target_link_libraries(ytm_engine
        PUBLIC ytm_compile_options nlohmann_json::nlohmann_json
        PRIVATE valijson CURL::libcurl)

if (WIN32)
    target_link_libraries(ytm_engine PUBLIC shell32 ole32 PRIVATE bcrypt crypt32 winhttp)
endif ()

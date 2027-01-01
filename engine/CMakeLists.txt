# ytm_engine â€” the YouTube Music engine. Pure C++23, no Qt: shared by the Qt app (main)
# and the WebView2 web-shell (ui/web branch).

add_library(ytm_engine STATIC
        # --- Core ---
        Private/Core/Logger.cpp
        Private/Core/LogCategories.cpp
        Private/Core/Result.cpp
        Private/Core/IdentityBoundFile.cpp
        Private/Core/Paths.cpp
        Private/Core/TaskPool.cpp
        Private/Core/RateLimiter.cpp
        Private/Core/Settings.cpp
        Private/Core/SchemaValidator.cpp
        Private/Core/Json.cpp
        Private/Core/ProcessHardening.cpp
        Private/Core/AtomicFile.cpp
        Private/Core/SafeFs.cpp
        Private/Core/Version.cpp
        # --- Crypto ---
        Private/Crypto/Hash.cpp
        # --- Cache ---
        Private/Cache/EncryptedFile.cpp
        Private/Cache/AudioCacheManager.cpp
        Private/Cache/OfflineDownloader.cpp
        Private/Cache/PartialDownload.cpp
        Private/Cache/ThumbnailCache.cpp
        Private/Cache/PageCache.cpp
        Private/Cache/DetailPageCache.cpp
        Private/Cache/ArtworkIdentity.cpp
        Private/Stream/CipherSolver.cpp
        Private/Stream/JsBoxReply.cpp
        Private/Stream/StreamResolver.cpp
        Private/Stream/StreamSource.cpp

        Private/Playback/NativeBackend.cpp
        Private/Playback/FallbackProtocol.cpp
        Private/Playback/FallbackView.cpp
        Private/Playback/BackendPolicy.cpp
        Private/Playback/PlaybackReporter.cpp
        Private/Playback/PlaybackController.cpp
        Private/Playback/PlaybackSessionState.cpp
        Private/Playback/SleepTimer.cpp
        Private/Playback/TrackTransition.cpp

        Private/Api/Engine.cpp
        # --- Net ---
        Private/Net/HttpClient.cpp
        Private/Net/SystemProxy.cpp
        Private/Net/NetworkMonitor.cpp
        Private/Net/NetworkPolicy.cpp
        Private/Net/PlatformNetConfig.cpp
        Private/Crypto/KeystoreEnvelope.cpp
        # --- Auth ---
        Private/Auth/AccountIdentity.cpp
        Private/Auth/AccountDirectory.cpp
        Private/Auth/AccountFiles.cpp
        Private/Auth/CookieJar.cpp
        Private/Auth/SapisidHash.cpp
        Private/Auth/CredentialStore.cpp
        Private/Auth/LoginPolicy.cpp
        Private/Auth/PlatformLogin.cpp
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
        Private/Audio/Fft.cpp
        Private/Audio/SpectrumAnalyzer.cpp
        Private/Audio/Mp4EditList.cpp
        Private/Audio/Mp4Validator.cpp
        Private/Audio/Mp4SampleReader.cpp
        Private/Audio/MiniaudioImpl.cpp
        Private/Audio/Player.cpp
        Private/Audio/RangeFetcher.cpp
        # --- History ---
        Private/History/HistoryRecorder.cpp
        Private/History/HistoryBackfill.cpp
        # --- Stats (13.1) ---
        Private/Stats/StatsService.cpp
        # --- MCP (13.2-13.5): the portable core the assistant uses too; the server is below ---
        Private/Mcp/ToolRegistry.cpp
        Private/Mcp/ConsentGate.cpp
        Private/Mcp/OutputSanitizer.cpp
        # --- Queue ---
        Private/Queue/QueueModel.cpp
        # --- Library ---
        Private/Library/SearchEngine.cpp
        Private/Library/LibraryCache.cpp
        Private/Library/LibraryEdits.cpp
        Private/Library/LibrarySyncScheduler.cpp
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
        # --- Assistant (13.7) ---
        Private/Assistant/ApiKeyStore.cpp
        Private/Assistant/AssistantService.cpp
        Private/Assistant/SseParser.cpp
        Private/Assistant/ProviderAdapters.cpp
        Private/Assistant/UntrustedText.cpp
        Private/Assistant/SafeMarkdown.cpp
        Private/Assistant/SpendLedger.cpp
        Private/Assistant/AssistantSession.cpp
        # --- Migration and two-way sync (ADR-0191 to ADR-0195): the types and the title
        # normalisation their match keys use; the rest is below ---
        Private/Migration/MigrationTypes.cpp
        Private/Migration/TrackMatcher.cpp
        # --- Liner Notes (13.8) ---
        Private/LinerNotes/LinerNotes.cpp
        # --- Update ---
        Private/Update/UpdateChecker.cpp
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
        Private/Jam/JamServers.cpp
        Private/Jam/JamServerAuth.cpp
        Private/Jam/EngineJamPlayer.cpp
        Private/Jam/SimulatedJamPlayer.cpp
        # curl WebSocket transport (ADR-0275): CreateJamTransport() on POSIX/Android; on Windows
        # only the conformance tests reference it, so the static library keeps it out of the app.
        Private/Jam/CurlJamTransport.cpp
        # --- Unrecorded Connect (plan 10.10) ---
        Private/Crypto/X25519.cpp
        Private/Connect/ConnectCrypto.cpp
        Private/Connect/ConnectPairing.cpp
        Private/Connect/ConnectDevices.cpp
        Private/Connect/ConnectHandoff.cpp
        Private/Connect/ConnectGroupStore.cpp
        Private/Connect/ConnectProtocol.cpp
        Private/Connect/ConnectClient.cpp
        Private/Connect/EngineConnectPlayer.cpp
        Private/Connect/SimulatedConnectPlayer.cpp
        Private/Connect/QrCode.cpp
        # --- Diagnostics (9.9) ---
        Private/Diagnostics/BundleRedactor.cpp
        Private/Diagnostics/ZipWriter.cpp
        Private/Diagnostics/DiagnosticBundle.cpp
        # Android exit traces (tombstones, ANR dumps) for the bundle (14.2.5, ADR-0322)
        Private/Diagnostics/CrashTrace.cpp
)

# The platform halves of the portable classes (ADR-0251).
include(${CMAKE_CURRENT_SOURCE_DIR}/PlatformSources.cmake)
target_sources(ytm_engine PRIVATE ${YTM_ENGINE_SEAM_SOURCES})

# Desktop-only modules, compiled out on Android (ADR-0262, ROADMAP 14.1.8): the MCP server, its
# tools and pairing (the pipe transport and McpService are Windows-only below), and the Spotify
# migration with two-way sync. On Android, Engine::Migration() returns a service that refuses
# every command (Platform/Android/MigrationService.cpp), so the engine API stays the same. Their
# tests run on the desktop.
set(YTM_ENGINE_DESKTOP_ONLY_SOURCES
        Private/Mcp/McpServer.cpp
        Private/Mcp/AiActivityLog.cpp
        Private/Mcp/MusicTools.cpp
        Private/Mcp/EngineToolHost.cpp
        Private/Mcp/McpPairingStore.cpp
        Private/Mcp/McpClientConfig.cpp
        Private/Migration/Pkce.cpp
        Private/Migration/OAuthLoopbackParse.cpp
        Private/Migration/SpotifyClient.cpp
        Private/Migration/SpotifyExport.cpp
        Private/Migration/MatchCache.cpp
        Private/Migration/MigrationJob.cpp
        Private/Migration/SyncPlanner.cpp
        Private/Migration/MigrationService.cpp)
if (ANDROID)
    target_sources(ytm_engine PRIVATE Private/Platform/Android/MigrationService.cpp)
else ()
    target_sources(ytm_engine PRIVATE ${YTM_ENGINE_DESKTOP_ONLY_SOURCES})
endif ()

if (WIN32)
    target_sources(ytm_engine PRIVATE Private/Platform/Win/WebView2Runtime.cpp Private/Platform/Win/CrashReporter.cpp
            Private/Platform/Win/ProcessIdentity.cpp Private/Platform/Win/McpPipeServer.cpp)
    # McpService checks pipe clients with ProcessIdentity (SIDs, image paths): the MCP transport
    # is Windows-only and compiled out on Android (ADR-0262, ADR-0265).
    target_sources(ytm_engine PRIVATE Private/Mcp/McpService.cpp)
    target_link_libraries(ytm_engine PRIVATE mfplat mfreadwrite mfuuid propsys)
    find_package(unofficial-webview2 CONFIG REQUIRED)
    target_link_libraries(ytm_engine PRIVATE unofficial::webview2::webview2)
endif ()

# Embed the metadata schema (single source of truth: Private/Library/metadata_schema.json).
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/Private/Library/metadata_schema.json YTM_METADATA_SCHEMA)
# Written to a .tmp and copied only when it differs (like JamSchemas.h below): file(WRITE)
# straight to the header gave it a new timestamp on every configure and rebuilt its users.
file(WRITE ${PROJECT_BINARY_DIR}/generated/generated/MetadataSchema.h.tmp
     "#pragma once\n// Generated from engine/Private/Library/metadata_schema.json\ninline constexpr const char* EmbeddedMetadataSchema = R\"schema(${YTM_METADATA_SCHEMA})schema\";\n")
configure_file(${PROJECT_BINARY_DIR}/generated/generated/MetadataSchema.h.tmp ${PROJECT_BINARY_DIR}/generated/generated/MetadataSchema.h COPYONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Private/Library/metadata_schema.json)

# Embed the Jam protocol schemas (single source of truth: protocol/jam/schemas, ADR-0065) as
# byte arrays, so the client validates against exactly what the server loads, with no file access.
set(YTM_JAM_SCHEMA_HEADER "#pragma once
// Generated from protocol/jam/schemas by engine/CMakeLists.txt. Do not edit.
#include <string>
")
# connect_*: Unrecorded Connect (plan 10.10, ADR-0200), the same files the server loads.
foreach (YTM_JAM_SCHEMA IN ITEMS common envelope events commands rest connect_events connect_commands connect_e2e)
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
if (NOT WIN32)
    # Hash and AesGcm on POSIX (Private/Platform/Posix); curl links the same libcrypto for TLS.
    find_package(OpenSSL REQUIRED)
    target_link_libraries(ytm_engine PRIVATE OpenSSL::Crypto)
    # Search folding (Private/Library/Utf8procFold.cpp, 14.1.4): the NDK's ICU needs API 31.
    find_package(utf8proc CONFIG REQUIRED)
    target_link_libraries(ytm_engine PRIVATE utf8proc::utf8proc)
endif ()
if (ANDROID)
    # AndroidAacDecoder (Platform/Android/AudioDecoder.cpp, ADR-0256): AMediaCodec, API 21+.
    target_link_libraries(ytm_engine PRIVATE mediandk)
    # Logger's sink (Platform/Android/LogSink.cpp): __android_log_write, so executables that
    # link the engine (tests, ytm-cli) need liblog too; the APK gets it from Qt anyway.
    target_link_libraries(ytm_engine PRIVATE log)
endif ()
find_package(unofficial-sqlite3 CONFIG REQUIRED)
target_link_libraries(ytm_engine PRIVATE unofficial::sqlite3::sqlite3)
find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h REQUIRED)
target_include_directories(ytm_engine SYSTEM PRIVATE ${MINIAUDIO_INCLUDE_DIR})

target_include_directories(ytm_engine PUBLIC ${PROJECT_BINARY_DIR}/generated)

# Version stamping (9.10.5): the git short SHA, refreshed on every build; only Version.cpp
# includes it. BYPRODUCTS lets Ninja see that an unchanged header means nothing to rebuild.
find_package(Git QUIET)
set(_ytmGitRevisionHeader ${PROJECT_BINARY_DIR}/generated/engine/Private/Core/GitRevision.h)
add_custom_target(ytm_git_revision
        COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOUTPUT=${_ytmGitRevisionHeader}
                "-DGIT_EXECUTABLE=${GIT_EXECUTABLE}" -P ${PROJECT_SOURCE_DIR}/cmake/GitRevision.cmake
        BYPRODUCTS ${_ytmGitRevisionHeader}
        COMMENT "Stamping the git revision"
        VERBATIM)
add_dependencies(ytm_engine ytm_git_revision)
set_source_files_properties(Private/Core/Version.cpp PROPERTIES
        COMPILE_DEFINITIONS "YTM_PROJECT_VERSION=\"${PROJECT_VERSION}\";YTM_RELEASE_BUILD=$<BOOL:${YTM_RELEASE_BUILD}>")
target_link_libraries(ytm_engine
        PUBLIC ytm_compile_options nlohmann_json::nlohmann_json
        PRIVATE valijson CURL::libcurl)

if (WIN32)
    target_link_libraries(ytm_engine PUBLIC shell32 ole32 PRIVATE bcrypt crypt32 ncrypt winhttp ws2_32)
    # M9-08: system DLLs that aren't KnownDLLs would be resolved from the exe's folder first
    # (a planted copy wins). Every executable that links the engine delay-loads them instead,
    # and the delay-load hook in Platform/Win/ProcessHardening.cpp loads them from System32 only.
    # /IGNORE:4199: an exe that never calls into one of them (ytm-cli has no crash reporter UI,
    # tests skip WebView2) gets "no imports found"; that's expected, not a new problem.
    set(YTM_DELAYLOAD_SYSTEM_DLLS bcrypt.dll crypt32.dll dbghelp.dll ncrypt.dll mfplat.dll mfreadwrite.dll userenv.dll winhttp.dll wintrust.dll
        CACHE INTERNAL "System DLLs every executable delay-loads from System32 (M9-08)")
    foreach (_ytmDll IN LISTS YTM_DELAYLOAD_SYSTEM_DLLS)
        target_link_options(ytm_engine INTERFACE /DELAYLOAD:${_ytmDll})
    endforeach ()
    target_link_options(ytm_engine INTERFACE /IGNORE:4199)
    target_link_libraries(ytm_engine INTERFACE delayimp)
endif ()

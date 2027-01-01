find_package(GTest CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
include(GoogleTest)

add_executable(ytm_engine_tests
        engine/Core/LoggerTests.cpp
        engine/Core/ResultTests.cpp
        engine/Core/IdentityBoundFileTests.cpp
        engine/Core/EventBusTests.cpp
        engine/Core/TaskPoolTests.cpp
        engine/Core/RateLimiterTests.cpp
        engine/Core/SettingsTests.cpp
        engine/Core/PathsTests.cpp
        engine/Core/PathsRootsTests.cpp
        engine/Core/SecureMemoryTests.cpp
        engine/Core/SafeFsTests.cpp
        engine/Core/SafeFsHandleTests.cpp
        engine/Core/VersionTests.cpp
        engine/Core/SchemaValidatorTests.cpp
        engine/Core/JsonTests.cpp
        engine/Core/ProcessHardeningTests.cpp
        engine/Core/CrashReporterTests.cpp
        engine/Core/ListDiffTests.cpp
        engine/Core/FsNoThrowTests.cpp
        engine/Core/AwaitCompletionTests.cpp
        engine/Diagnostics/DiagnosticsTests.cpp
        engine/Diagnostics/CrashTraceTests.cpp
        engine/Auth/AccountIdentityTests.cpp
        engine/Auth/AccountDirectoryTests.cpp
        engine/Auth/AccountFilesTests.cpp
        engine/Auth/AuthTests.cpp
        engine/Auth/SecretProtectorTests.cpp
        engine/Auth/WebView2RuntimeTests.cpp
        engine/Auth/LoginProfileTests.cpp
        engine/Auth/PlatformLoginTests.cpp
        engine/Net/HttpClientTests.cpp
        engine/Net/NetworkPolicyTests.cpp
        engine/InnerTube/InnerTubeTests.cpp
        engine/InnerTube/ParserTests.cpp
        engine/InnerTube/PagesV3Tests.cpp
        engine/InnerTube/RecordedFixtureTests.cpp
        engine/InnerTube/LiveParserTests.cpp
        engine/InnerTube/LiveAccountTests.cpp
        engine/InnerTube/LiveMutationTests.cpp
        engine/Audio/DecoderTests.cpp
        engine/Audio/Mp4EditListTests.cpp
        engine/Audio/Mp4ValidatorTests.cpp
        engine/Audio/Mp4SampleReaderTests.cpp
        engine/Audio/PeakLimiterTests.cpp
        engine/Audio/PlayerTests.cpp
        engine/Audio/RangeFetcherTests.cpp
        engine/Audio/ResamplerTests.cpp
        engine/Audio/VisualizerTapTests.cpp
        engine/Library/SearchEngineTests.cpp
        engine/Cache/CacheTests.cpp
        engine/Cache/OfflineDownloaderTests.cpp
        engine/Crypto/CryptoVectors.cpp
        engine/Crypto/CryptoVectorTests.cpp
        engine/Queue/QueueModelTests.cpp
        engine/Library/LibrarySyncTests.cpp
        engine/Library/LibraryAutoSyncTests.cpp
        engine/History/HistoryRecorderTests.cpp
        engine/History/HistoryBackfillTests.cpp
        engine/Assistant/SseParserTests.cpp
        engine/Assistant/AssistantPartsTests.cpp
        engine/Assistant/AssistantSessionTests.cpp
        engine/Assistant/AssistantConsentTests.cpp
        engine/Assistant/AssistantServiceTests.cpp
        engine/Stats/StatsServiceTests.cpp
        engine/Mcp/McpCoreTests.cpp
        engine/Mcp/MusicToolsTests.cpp
        engine/Mcp/McpTransportTests.cpp
        engine/Cache/ThumbnailTests.cpp
        engine/Cache/PageCacheTests.cpp
        engine/Cache/DetailPageCacheTests.cpp
        engine/Cache/ArtworkIdentityTests.cpp
        engine/Stream/StreamSpikeTests.cpp
        engine/Stream/JsSandboxTests.cpp
        engine/Stream/CipherSolverTests.cpp
        engine/Stream/StreamResolverTests.cpp
        engine/Stream/StreamSourceTests.cpp
        engine/Playback/FallbackBackendTests.cpp
        engine/Playback/FallbackViewTests.cpp
        engine/Playback/PlaybackReporterTests.cpp
        engine/Playback/PlaybackControllerTests.cpp
        engine/Playback/PlaybackSessionStateTests.cpp
        engine/Playback/SleepTimerTests.cpp
        engine/Playback/TrackTransitionTests.cpp
        engine/Api/EngineApiTests.cpp
        engine/Api/EngineLayoutTests.cpp
        engine/Api/PortableHeadersTests.cpp
        engine/Api/AndroidHostTests.cpp
        engine/Api/KeystoreEnvelopeTests.cpp
        engine/Net/PlatformNetConfigTests.cpp
        engine/Lyrics/LrcParserTests.cpp
        engine/Lyrics/LyricsSyncTests.cpp
        engine/Lyrics/LyricsProviderTests.cpp
        engine/Lyrics/LyricsCacheTests.cpp
        engine/Jam/Ed25519Tests.cpp
        engine/Jam/JamProtocolTests.cpp
        engine/Jam/JamServersTests.cpp
        engine/Jam/JamClientRetryTests.cpp
        engine/Jam/JamServerAuthTests.cpp
        engine/Jam/JamSyncTests.cpp
        engine/Jam/JamFollowerTests.cpp
        # Both Jam transports against a local Node server on 127.0.0.1 (ADR-0275); skipped without node.
        engine/Jam/JamTransportConformanceTests.cpp
        engine/Jam/NodeScriptProcess.cpp
        engine/Connect/ConnectTests.cpp
        engine/Update/UpdateCheckerTests.cpp
        engine/Migration/PkceLoopbackTests.cpp
        engine/Migration/SpotifyTests.cpp
        engine/Migration/MatcherPlannerTests.cpp
        engine/Migration/MigrationServiceTests.cpp
)
# Own main(): LIVE_* tests run only with YTM_TESTS_USE_REAL_PROFILE=1, whatever the filter (common/LiveTestMain.cpp).
target_link_libraries(ytm_engine_tests PRIVATE ytm_engine GTest::gtest unofficial::sqlite3::sqlite3)
target_sources(ytm_engine_tests PRIVATE common/LiveTestMain.cpp)
# Never the real profile unless YTM_TESTS_USE_REAL_PROFILE=1 (the win-debug-live preset; tests/common/TestHomeGuard.cpp).
target_sources(ytm_engine_tests PRIVATE common/TestHomeGuard.cpp)

# Suites that test a Windows implementation or call Windows APIs themselves (TESTING.md
# "Windows-only suites", 14.1.9), and the suites of modules Android compiles out (ADR-0262).
# Everything else in ytm_engine_tests also runs on the x86_64 emulator.
set(YTM_TESTS_WINDOWS_ONLY
        engine/Core/PathsTests.cpp
        engine/Core/SafeFsTests.cpp
        engine/Core/ProcessHardeningTests.cpp
        engine/Core/CrashReporterTests.cpp
        engine/Core/FsNoThrowTests.cpp
        engine/Auth/SecretProtectorTests.cpp
        engine/Auth/WebView2RuntimeTests.cpp
        engine/Auth/LoginProfileTests.cpp
        engine/Assistant/AssistantServiceTests.cpp
        engine/Mcp/McpTransportTests.cpp
        engine/Stream/JsSandboxTests.cpp
        engine/Stream/CipherSolverTests.cpp
        engine/Playback/FallbackBackendTests.cpp)
set(YTM_TESTS_DESKTOP_ONLY
        engine/Mcp/MusicToolsTests.cpp
        engine/Mcp/McpCoreTests.cpp
        engine/Assistant/AssistantConsentTests.cpp
        engine/Migration/PkceLoopbackTests.cpp
        engine/Migration/SpotifyTests.cpp
        engine/Migration/MatcherPlannerTests.cpp
        engine/Migration/MigrationServiceTests.cpp)
if (NOT WIN32)
    get_target_property(_ytmTestSources ytm_engine_tests SOURCES)
    list(REMOVE_ITEM _ytmTestSources ${YTM_TESTS_WINDOWS_ONLY})
    if (ANDROID)
        list(REMOVE_ITEM _ytmTestSources ${YTM_TESTS_DESKTOP_ONLY})
    endif ()
    set_property(TARGET ytm_engine_tests PROPERTY SOURCES ${_ytmTestSources})
endif ()
if (WIN32)
    target_link_libraries(ytm_engine_tests PRIVATE mfplat mfreadwrite mfuuid ws2_32)
    # Search folding parity (14.1.4): Android's utf8proc fold against this build's Windows fold.
    # utf8proc is a tests-feature dependency on Windows: a DLL next to the test programs, never shipped.
    find_package(utf8proc CONFIG REQUIRED)
    find_package(nlohmann_json CONFIG REQUIRED)
    target_sources(ytm_engine_tests PRIVATE engine/Library/SearchFoldParityTests.cpp ${PROJECT_SOURCE_DIR}/engine/Private/Library/Utf8procFold.cpp)
    target_link_libraries(ytm_engine_tests PRIVATE utf8proc::utf8proc)

    # The search tests (corpus, ranking, the 50k-track benchmark) once more, with the Android
    # Normalise (Platform/Posix/SearchNormalise.cpp over utf8proc) in place of the Windows one.
    add_executable(ytm_search_utf8proc_tests
            engine/Library/SearchEngineTests.cpp
            ${PROJECT_SOURCE_DIR}/engine/Private/Library/SearchEngine.cpp
            ${PROJECT_SOURCE_DIR}/engine/Private/Platform/Posix/SearchNormalise.cpp
            ${PROJECT_SOURCE_DIR}/engine/Private/Library/Utf8procFold.cpp)
    target_link_libraries(ytm_search_utf8proc_tests PRIVATE ytm_compile_options nlohmann_json::nlohmann_json utf8proc::utf8proc
            GTest::gtest GTest::gtest_main)
    gtest_discover_tests(ytm_search_utf8proc_tests TEST_PREFIX "Utf8proc." PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")
endif ()
add_dependencies(ytm_engine_tests ytm-jsbox)
# The Engine facade finds the sandbox next to the executable (installed layout), as ytm-cli does.
add_custom_command(TARGET ytm_engine_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ytm-jsbox> $<TARGET_FILE_DIR:ytm_engine_tests>/
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different $<TARGET_FILE_DIR:ytm-jsbox>/ejs $<TARGET_FILE_DIR:ytm_engine_tests>/ejs
        VERBATIM)
if (ANDROID)
    # 14.1.9: on the emulator the test runs in its own folder under /data/local/tmp, where
    # adb-run.ps1 pushes the data next to it (-File below): fixtures/, engine/ (the sources the
    # layout checks read) and jam/ (protocol/jam). The paths are relative to that folder.
    target_compile_definitions(ytm_engine_tests PRIVATE YTM_TEST_FIXTURES_DIR="fixtures"
            YTM_LOCAL_FIXTURES_DIR="local-fixtures"
            YTM_JAM_PROTOCOL_DIR="jam"
            YTM_TEST_SOURCE_DIR="."
            YTM_ENGINE_SOURCE_DIR="engine")
    # The decoder tests' AAC tone comes from the platform encoder (tests/engine/Audio/AacTestFile.h).
    # The AAC encoder and decoder tests use AMediaCodec, which needs a binder thread pool in a
    # bare executable from API 37 on (common/AndroidBinderThreadPool.cpp).
    target_sources(ytm_engine_tests PRIVATE common/AndroidBinderThreadPool.cpp)
    target_link_libraries(ytm_engine_tests PRIVATE mediandk dl)
    if (CMAKE_CROSSCOMPILING_EMULATOR)
        set_property(TARGET ytm_engine_tests PROPERTY CROSSCOMPILING_EMULATOR ${CMAKE_CROSSCOMPILING_EMULATOR}
                -File ${CMAKE_CURRENT_SOURCE_DIR}/fixtures -File ${PROJECT_SOURCE_DIR}/engine -File ${PROJECT_SOURCE_DIR}/protocol/jam)
    endif ()
    # Discovery runs the binary on the emulator (adb-run.ps1) when ctest starts, not at build
    # time: the build machine can't run an Android binary. No LIVE_ tests are registered here.
    gtest_discover_tests(ytm_engine_tests
            TEST_FILTER "-*LIVE_*"
            DISCOVERY_MODE PRE_TEST
            DISCOVERY_TIMEOUT 300
            PROPERTIES TIMEOUT 600)
else ()
    target_compile_definitions(ytm_engine_tests PRIVATE YTM_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
            # Gitignored: third-party captures (e.g. player base.js) that must not be committed.
            YTM_LOCAL_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/local/fixtures"
            YTM_JAM_PROTOCOL_DIR="${CMAKE_SOURCE_DIR}/protocol/jam"
            # Test helpers that live next to the tests (ws-conformance-server.mjs).
            YTM_TEST_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            # Structural checks that read engine sources (EngineLayoutTests, PortableHeadersTests).
            YTM_ENGINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}/engine")

    # Tests named LIVE_* hit the real account; they get the "live" label and are excluded from the default preset.
    gtest_discover_tests(ytm_engine_tests
            TEST_FILTER "-*LIVE_*"
            PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")
    gtest_discover_tests(ytm_engine_tests
            TEST_FILTER "*LIVE_*"
            TEST_SUFFIX ".live"
            PROPERTIES LABELS live)
endif ()

# libFuzzer targets (plan 13.7 / 13.10). Off by default: MSVC's /fsanitize=fuzzer needs the
# ASan runtime. Built from the parser sources alone so the instrumented code is just the parser.
option(YTM_BUILD_FUZZERS "Build libFuzzer targets (MSVC /fsanitize=fuzzer /fsanitize=address)" OFF)
if (YTM_BUILD_FUZZERS AND MSVC)
    add_executable(ytm_fuzz_sse fuzz/SseParserFuzz.cpp ${PROJECT_SOURCE_DIR}/engine/Private/Assistant/SseParser.cpp ${PROJECT_SOURCE_DIR}/engine/Private/Core/Result.cpp)
    target_include_directories(ytm_fuzz_sse PRIVATE ${PROJECT_SOURCE_DIR})
    target_compile_options(ytm_fuzz_sse PRIVATE /fsanitize=fuzzer /fsanitize=address /Zi /utf-8 /permissive-)
    target_compile_definitions(ytm_fuzz_sse PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    set_target_properties(ytm_fuzz_sse PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fuzz)

    # The MP4 sample reader in front of AMediaCodec (14.1.5): untrusted stream bytes.
    add_executable(ytm_fuzz_mp4 fuzz/Mp4SampleReaderFuzz.cpp ${PROJECT_SOURCE_DIR}/engine/Private/Audio/Mp4SampleReader.cpp ${PROJECT_SOURCE_DIR}/engine/Private/Core/Result.cpp)
    target_include_directories(ytm_fuzz_mp4 PRIVATE ${PROJECT_SOURCE_DIR})
    target_compile_options(ytm_fuzz_mp4 PRIVATE /fsanitize=fuzzer /fsanitize=address /Zi /utf-8 /permissive-)
    target_compile_definitions(ytm_fuzz_mp4 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    set_target_properties(ytm_fuzz_mp4 PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fuzz)
endif ()

# MCP transport tests start the real shim (13.3).
if (TARGET unrecorded-mcp)
    add_dependencies(ytm_engine_tests unrecorded-mcp)
    target_compile_definitions(ytm_engine_tests PRIVATE "YTM_SHIM_PATH_W=L\"$<TARGET_FILE:unrecorded-mcp>\"")
endif ()
# Jam client integration tests (10.6, 10.8.3): real C++ clients against the real Node server in
# server/jam (node on PATH, `npm ci` done there). Label "jam": out of the fast preset; run them
# with `ctest --preset win-debug-jam`. They skip themselves when node or node_modules is missing.
# JamServerProcess starts node as a child process (Windows only); not built for Android.
if (WIN32)
    add_executable(ytm_jam_integration_tests
            engine/Jam/JamIntegrationTests.cpp
            engine/Connect/ConnectIntegrationTests.cpp
            engine/Jam/JamServerProcess.cpp
            common/TestHomeGuard.cpp) # never the real profile
    target_link_libraries(ytm_jam_integration_tests PRIVATE ytm_engine GTest::gtest GTest::gtest_main)
    target_compile_definitions(ytm_jam_integration_tests PRIVATE YTM_JAM_SERVER_DIR="${CMAKE_SOURCE_DIR}/server/jam")
    gtest_discover_tests(ytm_jam_integration_tests
            DISCOVERY_TIMEOUT 30
            PROPERTIES LABELS jam TIMEOUT 120 ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")
endif ()

# drift-meter analysis (tools/drift-meter): pure DSP, no engine or account, so its own small executable.
add_executable(ytm_drift_meter_tests tools/DriftMeterTests.cpp)
target_link_libraries(ytm_drift_meter_tests PRIVATE ytm_drift_analysis GTest::gtest GTest::gtest_main)
if (ANDROID)
    gtest_discover_tests(ytm_drift_meter_tests DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 120)
else ()
    gtest_discover_tests(ytm_drift_meter_tests)
endif ()

# The search tests with the 50k-track benchmark, optimised (-O2, NDEBUG, so the 5 ms budget is
# asserted) in an otherwise Debug Android build: the emulator number for PERFORMANCE.md (14.1.9).
if (ANDROID)
    find_package(utf8proc CONFIG REQUIRED)
    find_package(nlohmann_json CONFIG REQUIRED)
    add_executable(ytm_search_bench_tests
            engine/Library/SearchEngineTests.cpp
            ${PROJECT_SOURCE_DIR}/engine/Private/Library/SearchEngine.cpp
            ${PROJECT_SOURCE_DIR}/engine/Private/Platform/Posix/SearchNormalise.cpp
            ${PROJECT_SOURCE_DIR}/engine/Private/Library/Utf8procFold.cpp)
    target_link_libraries(ytm_search_bench_tests PRIVATE ytm_compile_options nlohmann_json::nlohmann_json utf8proc::utf8proc
            GTest::gtest GTest::gtest_main)
    target_compile_options(ytm_search_bench_tests PRIVATE -O2)
    target_compile_definitions(ytm_search_bench_tests PRIVATE NDEBUG)
    gtest_discover_tests(ytm_search_bench_tests TEST_PREFIX "Optimised." DISCOVERY_MODE PRE_TEST DISCOVERY_TIMEOUT 120)
endif ()

# The Android AAC decoder fixture run (14.1.5, ADR-0256): a standalone program, no gtest. It
# encodes its own tone with the platform AAC encoder and checks CreatePlatformDecoder on it.
if (ANDROID)
    add_executable(ytm_aac_decoder_check android/AacDecoderDeviceCheck.cpp common/AndroidBinderThreadPool.cpp)
    target_include_directories(ytm_aac_decoder_check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/engine/Audio)
    target_link_libraries(ytm_aac_decoder_check PRIVATE ytm_engine mediandk dl)
    add_test(NAME android_aac_decoder_check COMMAND ytm_aac_decoder_check)
    set_tests_properties(android_aac_decoder_check PROPERTIES TIMEOUT 300 FAIL_REGULAR_EXPRESSION "(^|\n)FAIL ")
endif ()

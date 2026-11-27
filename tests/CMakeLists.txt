find_package(GTest CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
include(GoogleTest)

add_executable(ytm_engine_tests
        engine/Core/LoggerTests.cpp
        engine/Core/ResultTests.cpp
        engine/Core/EventBusTests.cpp
        engine/Core/TaskPoolTests.cpp
        engine/Core/RateLimiterTests.cpp
        engine/Core/SettingsTests.cpp
        engine/Core/PathsTests.cpp
        engine/Core/SafeFsTests.cpp
        engine/Core/VersionTests.cpp
        engine/Core/SchemaValidatorTests.cpp
        engine/Core/JsonTests.cpp
        engine/Core/ProcessHardeningTests.cpp
        engine/Core/CrashReporterTests.cpp
        engine/Diagnostics/DiagnosticsTests.cpp
        engine/Auth/AccountIdentityTests.cpp
        engine/Auth/AuthTests.cpp
        engine/Auth/SecretProtectorTests.cpp
        engine/Auth/WebView2RuntimeTests.cpp
        engine/Auth/LoginProfileTests.cpp
        engine/Net/HttpClientTests.cpp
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
        engine/Audio/PlayerTests.cpp
        engine/Audio/RangeFetcherTests.cpp
        engine/Audio/ResamplerTests.cpp
        engine/Library/SearchEngineTests.cpp
        engine/Cache/CacheTests.cpp
        engine/Queue/QueueModelTests.cpp
        engine/Library/LibrarySyncTests.cpp
        engine/History/HistoryRecorderTests.cpp
        engine/History/HistoryBackfillTests.cpp
        engine/Stats/StatsServiceTests.cpp
        engine/Mcp/McpCoreTests.cpp
        engine/Mcp/MusicToolsTests.cpp
        engine/Mcp/McpTransportTests.cpp
        engine/Cache/ThumbnailTests.cpp
        engine/Stream/StreamSpikeTests.cpp
        engine/Stream/JsSandboxTests.cpp
        engine/Stream/CipherSolverTests.cpp
        engine/Stream/StreamResolverTests.cpp
        engine/Stream/StreamSourceTests.cpp
        engine/Playback/FallbackBackendTests.cpp
        engine/Playback/PlaybackReporterTests.cpp
        engine/Playback/PlaybackControllerTests.cpp
        engine/Api/EngineApiTests.cpp
        engine/Lyrics/LrcParserTests.cpp
        engine/Lyrics/LyricsSyncTests.cpp
        engine/Lyrics/LyricsProviderTests.cpp
        engine/Lyrics/LyricsCacheTests.cpp
        engine/Update/UpdateCheckerTests.cpp
)
target_link_libraries(ytm_engine_tests PRIVATE ytm_engine GTest::gtest GTest::gtest_main unofficial::sqlite3::sqlite3)
# Never the real profile unless a live test is selected (tests/common/TestHomeGuard.cpp).
target_sources(ytm_engine_tests PRIVATE common/TestHomeGuard.cpp)
if (WIN32)
    target_link_libraries(ytm_engine_tests PRIVATE mfplat mfreadwrite mfuuid)
endif ()
add_dependencies(ytm_engine_tests ytm-jsbox)
# The Engine facade finds the sandbox next to the executable (installed layout), as ytm-cli does.
add_custom_command(TARGET ytm_engine_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ytm-jsbox> $<TARGET_FILE_DIR:ytm_engine_tests>/
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different $<TARGET_FILE_DIR:ytm-jsbox>/ejs $<TARGET_FILE_DIR:ytm_engine_tests>/ejs
        VERBATIM)
target_compile_definitions(ytm_engine_tests PRIVATE YTM_TEST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures"
        # Gitignored: third-party captures (e.g. player base.js) that must not be committed.
        YTM_LOCAL_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/local/fixtures")

# Tests named LIVE_* hit the real account; they get the "live" label and are excluded from the default preset.
gtest_discover_tests(ytm_engine_tests
        TEST_FILTER "-*LIVE_*"
        PROPERTIES ENVIRONMENT "YTM_DESKTOP_HOME=${CMAKE_CURRENT_BINARY_DIR}/test-home")
gtest_discover_tests(ytm_engine_tests
        TEST_FILTER "*LIVE_*"
        TEST_SUFFIX ".live"
        PROPERTIES LABELS live)

# MCP transport tests start the real shim (13.3).
if (TARGET unrecorded-mcp)
    add_dependencies(ytm_engine_tests unrecorded-mcp)
    target_compile_definitions(ytm_engine_tests PRIVATE "YTM_SHIM_PATH_W=L\"$<TARGET_FILE:unrecorded-mcp>\"")
endif ()

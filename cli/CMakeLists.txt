# ytm-cli — headless driver for the engine (dev tooling, live tests, Jam test clients).
add_executable(ytm-cli Main.cpp JamClientCommand.cpp ConnectClientCommand.cpp)
target_link_libraries(ytm-cli PRIVATE ytm_engine)

# Stream resolution runs the JS sandbox from the executable's own folder
# (JsSandbox::DefaultExePath, CipherSolver::DefaultSolverDir): ship it and the
# hash-pinned solver next to ytm-cli, the same layout the installer uses.
add_dependencies(ytm-cli ytm-jsbox)

# 14.1.9: on the x86_64 emulator ytm-cli is a test driver only (ANDROID_PORTABILITY.md), run
# through adb-run.ps1 with offline commands and the repository's fixtures; nothing reaches the
# network. @HOME@ is the run's scratch home on the device (adb-run.ps1).
if (ANDROID)
    # play-file decodes with AMediaCodec, which needs a binder thread pool in a bare executable.
    target_sources(ytm-cli PRIVATE ${PROJECT_SOURCE_DIR}/tests/common/AndroidBinderThreadPool.cpp)
    target_link_libraries(ytm-cli PRIVATE dl)
endif ()
if (ANDROID AND CMAKE_CROSSCOMPILING_EMULATOR AND YTM_BUILD_TESTS)
    set_property(TARGET ytm-cli PROPERTY CROSSCOMPILING_EMULATOR ${CMAKE_CROSSCOMPILING_EMULATOR}
            -Env YTM_DESKTOP_HOME=@HOME@ -File ${PROJECT_SOURCE_DIR}/tests/fixtures)
    add_test(NAME android_cli_version COMMAND ytm-cli version)
    set_tests_properties(android_cli_version PROPERTIES PASS_REGULAR_EXPRESSION "ytm-cli [0-9]+\\.[0-9]+\\.[0-9]+" TIMEOUT 120)
    add_test(NAME android_cli_paths COMMAND ytm-cli paths)
    set_tests_properties(android_cli_paths PROPERTIES PASS_REGULAR_EXPRESSION "data: +/data/local/tmp/ytm-run/runs/" TIMEOUT 120)
    # A fixture through the scrubber, written to the run's home on the device.
    add_test(NAME android_cli_scrub COMMAND ytm-cli scrub fixtures/recorded/lyrics.json @HOME@/scrubbed.json)
    set_tests_properties(android_cli_scrub PROPERTIES PASS_REGULAR_EXPRESSION "scrubbed -> /data/local/tmp/ytm-run/runs/" TIMEOUT 120)
endif ()
add_custom_command(TARGET ytm-cli POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ytm-jsbox> $<TARGET_FILE_DIR:ytm-cli>/
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different $<TARGET_FILE_DIR:ytm-jsbox>/ejs $<TARGET_FILE_DIR:ytm-cli>/ejs
        VERBATIM)

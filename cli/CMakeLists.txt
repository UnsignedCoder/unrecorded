# ytm-cli — headless driver for the engine (dev tooling, live tests, Jam test clients).
add_executable(ytm-cli Main.cpp JamClientCommand.cpp ConnectClientCommand.cpp)
target_link_libraries(ytm-cli PRIVATE ytm_engine)

# Stream resolution runs the JS sandbox from the executable's own folder
# (JsSandbox::DefaultExePath, CipherSolver::DefaultSolverDir): ship it and the
# hash-pinned solver next to ytm-cli, the same layout the installer uses.
add_dependencies(ytm-cli ytm-jsbox)
add_custom_command(TARGET ytm-cli POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ytm-jsbox> $<TARGET_FILE_DIR:ytm-cli>/
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different $<TARGET_FILE_DIR:ytm-jsbox>/ejs $<TARGET_FILE_DIR:ytm-cli>/ejs
        VERBATIM)

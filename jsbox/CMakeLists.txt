# ytm-jsbox: the out-of-process JavaScript sandbox (ADR-0010b; out of process since ADR-0010). Deliberately tiny and isolated:
# no engine code, no network code. Just QuickJS + a JSON line protocol.
find_package(qjs CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

add_executable(ytm-jsbox Main.cpp)
# Always run optimised QuickJS, even in Debug builds: unoptimised QuickJS needs over 30 s to
# preprocess base.js (vs 5.6 s). The box links the release qjs.lib with the release CRT
# (Main.cpp itself is trivial glue and may stay unoptimised).
set_target_properties(qjs PROPERTIES MAP_IMPORTED_CONFIG_DEBUG Release)
set_property(TARGET ytm-jsbox PROPERTY MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
target_link_libraries(ytm-jsbox PRIVATE ytm_compile_options qjs nlohmann_json::nlohmann_json)
# meriyah parses 2.7 MB of base.js recursively. A 32 MB native stack makes QuickJS's own
# stack check (16 MB) fire first, instead of a hard stack-overflow crash.
if (MSVC)
    target_link_options(ytm-jsbox PRIVATE /STACK:33554432)
endif ()
# Dynamic CRT like the rest of the triplet (qjs.lib is /MD). Isolation comes from the
# capability-less AppContainer + job object the engine launches it with (JsSandbox.cpp), not
# from the CRT choice.

# The vetted yt-dlp-ejs solver (third_party/yt-dlp-ejs, ADR-0016) ships next to the box.
# CipherSolver checks both files' SHA-256 before loading them.
set(YTM_EJS_DIR ${PROJECT_SOURCE_DIR}/third_party/yt-dlp-ejs/0.8.0)
add_custom_command(TARGET ytm-jsbox POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:ytm-jsbox>/ejs
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${YTM_EJS_DIR}/core.min.js ${YTM_EJS_DIR}/lib.min.js ${YTM_EJS_DIR}/LICENSE $<TARGET_FILE_DIR:ytm-jsbox>/ejs/
        VERBATIM)

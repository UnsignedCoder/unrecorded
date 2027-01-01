# The out-of-process JavaScript sandbox (ADR-0010b; out of process since ADR-0010; Android ADR-0255).
# Deliberately tiny and isolated: no engine code, no network code. Just QuickJS + a JSON line protocol.
#  - ytm_jsbox_loop: the request loop both platforms share (RunJsBoxLoop, JsBoxLoop.h)
#  - ytm-jsbox:      the desktop's box executable (stdin/stdout)
#  - ytm_jsbox:      Android's libytm_jsbox.so for the isolated JsBoxService (a socket over binder)
find_package(qjs CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

# Always run optimised QuickJS, even in Debug builds: unoptimised QuickJS needs over 30 s to
# preprocess base.js (vs 5.6 s). The box links the release qjs with the release CRT (the loop
# itself is trivial glue and may stay unoptimised).
set_target_properties(qjs PROPERTIES MAP_IMPORTED_CONFIG_DEBUG Release)

if (WIN32)
    set(_ytmJsBoxIo JsBoxIoWin.cpp)
else ()
    set(_ytmJsBoxIo JsBoxIoPosix.cpp)
endif ()
add_library(ytm_jsbox_loop STATIC JsBoxLoop.cpp ${_ytmJsBoxIo})
set_property(TARGET ytm_jsbox_loop PROPERTY MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
set_property(TARGET ytm_jsbox_loop PROPERTY POSITION_INDEPENDENT_CODE ON)
target_link_libraries(ytm_jsbox_loop PUBLIC ytm_compile_options qjs nlohmann_json::nlohmann_json)

add_executable(ytm-jsbox Main.cpp)
set_property(TARGET ytm-jsbox PROPERTY MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
target_link_libraries(ytm-jsbox PRIVATE ytm_jsbox_loop)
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
set(YTM_EJS_DIR ${YTM_EJS_DIR} PARENT_SCOPE)
add_custom_command(TARGET ytm-jsbox POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:ytm-jsbox>/ejs
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${YTM_EJS_DIR}/core.min.js ${YTM_EJS_DIR}/lib.min.js ${YTM_EJS_DIR}/LICENSE $<TARGET_FILE_DIR:ytm-jsbox>/ejs/
        VERBATIM)

if (ANDROID)
    # libytm_jsbox.so (ADR-0255, ADR-0337): loaded only in the isolated :jsbox process. The
    # seccomp baseline is a static library too, so the emulator tests can install it in a child.
    add_library(ytm_jsbox_seccomp STATIC Android/Seccomp.cpp)
    set_property(TARGET ytm_jsbox_seccomp PROPERTY POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(ytm_jsbox_seccomp PUBLIC ytm_compile_options nlohmann_json::nlohmann_json)

    add_library(ytm_jsbox SHARED Android/JsBoxJni.cpp)
    set_target_properties(ytm_jsbox PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_libraries(ytm_jsbox PRIVATE ytm_jsbox_loop ytm_jsbox_seccomp log)
    # Only JNI_OnLoad is exported; every symbol resolves at link time; 16 KB pages (ADR-0260).
    target_link_options(ytm_jsbox PRIVATE "LINKER:--no-undefined" "LINKER:--exclude-libs,ALL" "LINKER:-z,max-page-size=16384")
endif ()

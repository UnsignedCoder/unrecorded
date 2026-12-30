# ytm-android-smoke: a native test binary for tools/android/adb-run.ps1 (ROADMAP 14.0.5, ADR-0249).
# It links one shared library of ours and the NDK's libc++_shared.so, so a run on the emulator
# proves that adb-run pushes the binary with its .so files, streams stdout and stderr, and returns
# the exit code. Android builds only; no engine code.
#   ctest --preset android-x64-debug        (with an emulator running: tools/android/emulator.ps1 start)

add_library(ytm_android_smoke_lib SHARED SmokeLib.cpp)
target_link_libraries(ytm_android_smoke_lib PRIVATE ytm_compile_options)

add_executable(ytm-android-smoke Main.cpp)
target_link_libraries(ytm-android-smoke PRIVATE ytm_compile_options ytm_android_smoke_lib)

# CMAKE_CROSSCOMPILING_EMULATOR (the x64 preset) runs each test through adb-run.ps1.
add_test(NAME android_smoke_runs COMMAND ytm-android-smoke --exit 0 hello)
set_tests_properties(android_smoke_runs PROPERTIES
        PASS_REGULAR_EXPRESSION "smoke: lib says 42.*smoke: argv\\[3\\]=hello"
        TIMEOUT 120)
# Exit 3 must reach ctest as a failure, so this test passes only if the exit code came through.
add_test(NAME android_smoke_exit_code COMMAND ytm-android-smoke --exit 3)
set_tests_properties(android_smoke_exit_code PROPERTIES WILL_FAIL TRUE TIMEOUT 120)

# Unrecorded for Android (ROADMAP 14.2, docs/PLATFORM_ANDROID.md). Two native libraries:
#  - libytm_engine.so (target ytm_engine_shared): the static engine wrapped whole, plus EngineHost
#    and the JNI glue. UnrecordedApplication loads it before Qt, so the engine outlives the
#    activity (ADR-0253, ADR-0286).
#  - libUnrecorded_<abi>.so (target Unrecorded): Qt's main() and the QML UI (the static ytm_ui
#    module); it links to the first, so the process has one engine (ADR-0326).
# The APK: cmake --build --preset android-x64-debug --target Unrecorded_make_apk (or android-debug
# for arm64). Kotlin glue, the manifest and the Gradle files are in package/ (Qt's
# QT_ANDROID_PACKAGE_SOURCE_DIR, copied over Qt's template by androiddeployqt).

if (NOT ANDROID_MIN_SDK_VERSION)
    set(ANDROID_MIN_SDK_VERSION 30)   # Android 11 (ADR-0260); the presets set it
endif ()

find_package(Qt6 6.12 REQUIRED COMPONENTS Quick)
qt_standard_project_setup(REQUIRES 6.12)

add_library(ytm_engine_shared SHARED
        native/EngineHost.cpp
        native/JniOnLoad.cpp
        native/AndroidHostJni.cpp
        native/HostSelfTest.cpp
        native/PlaybackJni.cpp
        native/PlaybackFixtures.cpp
        native/DiagnosticsJni.cpp
        native/DownloadJni.cpp
        native/WebJni.cpp
        native/WebSelfTest.cpp)
set_target_properties(ytm_engine_shared PROPERTIES OUTPUT_NAME ytm_engine)
find_package(nlohmann_json CONFIG REQUIRED)
target_link_libraries(ytm_engine_shared
        PUBLIC ytm_compile_options
        PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,ytm_engine>" nlohmann_json::nlohmann_json aaudio log android mediandk)
# Debug builds can run the engine offline on locally made test tracks (ADR-0334); release builds
# compile PlaybackFixtures.cpp's stubs only. The tone encoder is the tests' header-only one.
target_compile_definitions(ytm_engine_shared PRIVATE "YTM_PLAYBACK_FIXTURES=$<IF:$<CONFIG:Debug>,1,0>")
# Every symbol must resolve at link time (a missing platform function fails here, not at
# System.loadLibrary), and the library is 16 KB page-aligned (ADR-0260, target 37).
target_link_options(ytm_engine_shared PRIVATE "LINKER:--no-undefined" "LINKER:-z,max-page-size=16384")

# The UI is the desktop's QML module (ytm_ui, "YtmDesktop", app/CMakeLists.txt) in its phone form:
# main() loads MMain.qml from it (ADR-0326). androiddeployqt scans app/qml for the Qt QML
# modules to package. Links from intents (14.2.4): AndroidLinks binds LinkIntents.kt to the
# LinkInbox inside ytm_ui, which the shell's MLinkIntake reads.
qt_add_executable(Unrecorded ui/main.cpp
        ui/AndroidLinks.cpp ui/AndroidLinks.h)

set_target_properties(Unrecorded PROPERTIES
        QT_ANDROID_PACKAGE_NAME "com.unsignedhub.unrecorded"
        QT_ANDROID_APP_NAME "Unrecorded"
        QT_ANDROID_MIN_SDK_VERSION ${ANDROID_MIN_SDK_VERSION}
        QT_ANDROID_TARGET_SDK_VERSION 37
        # The verified SDK platform (tools/dev-shell-android.ps1), as in tools/android-hello.
        QT_ANDROID_COMPILE_SDK_VERSION "android-37.0"
        QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
        QT_ANDROID_VERSION_CODE 1
        QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/package"
        QT_QML_ROOT_PATH "${PROJECT_SOURCE_DIR}/app/qml")

target_link_libraries(Unrecorded PRIVATE ytm_compile_options Qt6::Quick ytm_engine_shared ytm_ui ytm_uiplugin)
target_include_directories(Unrecorded PRIVATE ${PROJECT_SOURCE_DIR})
target_link_options(Unrecorded PRIVATE "LINKER:-z,max-page-size=16384")

# Symbols for crash reports (14.2.5, ADR-0324): androiddeployqt strips the copies that go into the
# APK; the linked libraries keep their symbols. Each build copies them to
# <build>/symbols/<abi>/, next to the APK's build tree, for ndk-stack / llvm-symbolizer against a
# tombstone's build IDs (docs/BUILD.md "Symbols for Android crashes"). Never shipped.
set(YTM_ANDROID_SYMBOLS_DIR "${CMAKE_BINARY_DIR}/symbols/${ANDROID_ABI}")
foreach (Lib IN ITEMS ytm_engine_shared Unrecorded)
    add_custom_command(TARGET ${Lib} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${YTM_ANDROID_SYMBOLS_DIR}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${Lib}>" "${YTM_ANDROID_SYMBOLS_DIR}/"
            COMMENT "Keeping unstripped $<TARGET_FILE_NAME:${Lib}> in symbols/${ANDROID_ABI}"
            VERBATIM)
endforeach ()

# The JS sandbox (14.1.6, ADR-0255): libytm_jsbox.so, loaded only by the isolated JsBoxService,
# and the vetted solver as APK assets (assets/ejs), which AndroidHost.kt copies to
# noBackupFilesDir/jsbox/ejs where CipherSolver looks. Qt's Gradle project reads assets/ from
# android-build/, which androiddeployqt fills without clearing it.
add_dependencies(Unrecorded ytm_jsbox)
set_property(TARGET Unrecorded APPEND PROPERTY QT_ANDROID_EXTRA_LIBS $<TARGET_FILE:ytm_jsbox>)
set(_ytmEjsAssets ${CMAKE_CURRENT_BINARY_DIR}/android-build/assets/ejs)
add_custom_target(Unrecorded_ejs_assets
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_ytmEjsAssets}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${YTM_EJS_DIR}/core.min.js ${YTM_EJS_DIR}/lib.min.js ${YTM_EJS_DIR}/LICENSE ${_ytmEjsAssets}/
        VERBATIM)
add_dependencies(Unrecorded Unrecorded_ejs_assets)

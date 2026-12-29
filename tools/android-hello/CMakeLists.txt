# app-android-hello: the Android toolchain smoke test (ROADMAP 14.0, ADR-0248). A minimal Qt Quick
# app built with qt_add_executable and packaged by androiddeployqt into a debug-signed APK. It
# links no engine code, so it proves Qt for Android, the NDK, the SDK, the JDK and Gradle work
# before the engine is ported. Build: cmake --build --preset android-debug --target app-android-hello_make_apk

if (NOT ANDROID_MIN_SDK_VERSION)
    set(ANDROID_MIN_SDK_VERSION 30)   # Android 11 (ADR-0260); the presets set it
endif ()

find_package(Qt6 6.12 REQUIRED COMPONENTS Quick)
qt_standard_project_setup(REQUIRES 6.12)

qt_add_executable(app-android-hello main.cpp)
qt_add_qml_module(app-android-hello
        URI AndroidHello
        VERSION 1.0
        QML_FILES Main.qml)

set_target_properties(app-android-hello PROPERTIES
        QT_ANDROID_PACKAGE_NAME "com.unsignedhub.unrecorded"
        QT_ANDROID_APP_NAME "Unrecorded Hello"
        QT_ANDROID_MIN_SDK_VERSION ${ANDROID_MIN_SDK_VERSION}
        QT_ANDROID_TARGET_SDK_VERSION 37
        # The verified SDK platform (tools/dev-shell-android.ps1). Unset, Qt takes the newest one
        # installed (android-37.1 on the build machine), which was not checked.
        QT_ANDROID_COMPILE_SDK_VERSION "android-37.0"
        QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
        QT_ANDROID_VERSION_CODE 1
        # Our overrides of Qt's Android template: only the Gradle wrapper pin (9.9.4).
        QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android")

target_link_libraries(app-android-hello PRIVATE ytm_compile_options Qt6::Quick)

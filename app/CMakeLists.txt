# Qt Quick application. Skipped (with a message) until Qt 6.12+ is available at QT_ROOT;
# see tools/build-qt.ps1 and docs/BUILD.md.
find_package(Qt6 6.12 QUIET COMPONENTS Quick)
if (NOT Qt6_FOUND)
    message(STATUS "Qt 6.12+ not found: skipping the app target (set QT_ROOT, see docs/BUILD.md)")
    return()
endif ()

qt_standard_project_setup(REQUIRES 6.12)

qt_add_executable(ytm-desktop WIN32
        Private/Main.cpp
        Private/Bridge/EngineBridge.cpp
        Public/Bridge/EngineBridge.h
)

qt_add_qml_module(ytm-desktop
        URI YtmDesktop
        VERSION 1.0
        QML_FILES
            qml/Main.qml
)

target_include_directories(ytm-desktop PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(ytm-desktop PRIVATE ytm_engine Qt6::Quick)

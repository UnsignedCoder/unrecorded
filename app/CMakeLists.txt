# Qt Quick application. Skipped (with a message) until Qt 6.12+ is available at QT_ROOT;
# see tools/build-qt.ps1 and docs/BUILD.md.
find_package(Qt6 6.12 QUIET COMPONENTS Quick)
if (NOT Qt6_FOUND)
    message(STATUS "Qt 6.12+ not found: skipping the app target (set QT_ROOT, see docs/BUILD.md)")
    return()
endif ()

# Guard against a silent ABI break: an MSVC Debug app (debug CRT) linked against release-only
# Qt misreads STL types across the DLL boundary (QString::fromStdWString returned empty strings).
if (MSVC AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    get_target_property(_ytmQtCoreDebugDll Qt6::Core IMPORTED_LOCATION_DEBUG)
    if (NOT _ytmQtCoreDebugDll OR NOT EXISTS "${_ytmQtCoreDebugDll}")
        message(WARNING "Qt at ${Qt6_DIR} has no debug libraries: skipping the app in this Debug build. "
                        "Use the win-release preset, or rebuild Qt with tools/build-qt.ps1 (debug-and-release).")
        return()
    endif ()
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

# The repo root for our "app/Public/..." includes, plus every Public/ folder that holds a
# QML_ELEMENT header: qmltyperegistrar's generated code includes those by bare file name.
target_include_directories(ytm-desktop PRIVATE ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/Public/Bridge)
target_link_libraries(ytm-desktop PRIVATE ytm_engine Qt6::Quick)

# Deploy Qt next to the exe after every build, exactly as the installer will. HardenProcess()
# removes PATH and the CWD from DLL search, so a dev run must not depend on Qt's bin folder
# being on PATH (Phase 0 finding: QML plugins failed to load their dependencies otherwise).
get_target_property(_ytmQmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_ytmQtBin "${_ytmQmake}" DIRECTORY)
find_program(YTM_WINDEPLOYQT windeployqt HINTS "${_ytmQtBin}" NO_DEFAULT_PATH REQUIRED)
add_custom_command(TARGET ytm-desktop POST_BUILD
        COMMAND "${YTM_WINDEPLOYQT}" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml"
                --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime
                $<IF:$<CONFIG:Debug>,--debug,--release>
                "$<TARGET_FILE:ytm-desktop>"
        COMMENT "windeployqt: deploying Qt runtime next to ytm-desktop.exe"
        VERBATIM)

if (MSVC)
    # C4702 (unreachable code) fires inside Qt's own inline headers (qvariant.h, qjsengine.h)
    # at code generation, where /external:W0 can't suppress it. Ours would also be hidden,
    # so the engine (which doesn't include Qt) keeps the warning on.
    target_compile_options(ytm-desktop PRIVATE /wd4702)
endif ()

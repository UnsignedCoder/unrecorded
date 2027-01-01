# Qt Quick application. Skipped (with a message) until Qt 6.12+ is available at QT_ROOT;
# see tools/build-qt.ps1 and docs/BUILD.md.
find_package(Qt6 6.12 QUIET COMPONENTS Quick Network ShaderTools)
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

# QML singletons in the module (plan 7.11: the context-menu entry point).
set_source_files_properties(qml/design/ItemMenus.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

# The UI is one static QML module ("YtmDesktop"): C++ bridges/models/theme plus the QML design
# system and pages. The app links it; the QtTest and Qt Quick Test runners link the same one.
qt_add_library(ytm_ui STATIC)
# Player view state (7.1 to 7.13), shared by the player bar, Now Playing, queue and mini player.
set_source_files_properties(qml/player/PlayerUi.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
# Phone tokens and the open-overlay stack (14.5.1, 14.5.3).
set_source_files_properties(qml/mobile/MTokens.qml qml/mobile/MOverlays.qml qml/mobile/MOffline.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(ytm_ui
        URI YtmDesktop
        VERSION 1.0
        # Must end in the URI so qmllint and the Quick Test runner find the module.
        OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/YtmDesktop
        SOURCES
            Private/Bridge/BridgeSupport.cpp       Public/Bridge/BridgeSupport.h
            Private/Bridge/EngineBridge.cpp        Public/Bridge/EngineBridge.h
            Private/Bridge/PlayerBridge.cpp        Public/Bridge/PlayerBridge.h
            Private/Bridge/Artwork.cpp             Public/Bridge/Artwork.h
            Private/Bridge/ActionBridge.cpp        Public/Bridge/ActionBridge.h
            Private/Bridge/SettingsBridge.cpp      Public/Bridge/SettingsBridge.h
            Private/Bridge/JamBridge.cpp           Public/Bridge/JamBridge.h
            Private/Bridge/ConnectBridge.cpp       Public/Bridge/ConnectBridge.h
            Private/Bridge/UpdateBridge.cpp        Public/Bridge/UpdateBridge.h
            Private/Bridge/AssistantBridge.cpp     Public/Bridge/AssistantBridge.h
            Private/Models/LinerNotesModel.cpp     Public/Models/LinerNotesModel.h
            Private/Models/VariantListModel.cpp    Public/Models/VariantListModel.h
            Private/Models/PageModels.cpp          Public/Models/PageModels.h
            Private/Models/SearchModels.cpp        Public/Models/SearchModels.h
            Private/Models/PageFixtures.cpp        Public/Models/PageFixtures.h

            Private/Models/CollectionPageModel.cpp Public/Models/CollectionPageModel.h
            Private/Models/CollectionStore.cpp     Public/Models/CollectionStore.h
            Private/Models/ArtistPageModel.cpp     Public/Models/ArtistPageModel.h
            Private/Models/RelatedModel.cpp        Public/Models/RelatedModel.h
            Private/Models/PageCacheInfo.cpp       Public/Models/PageCacheInfo.h
            Private/Models/MapListModel.cpp        Public/Models/MapListModel.h
            Private/Design/Theme.cpp               Public/Design/Theme.h
            Private/Design/ThemeManager.cpp        Public/Design/ThemeManager.h
            Private/Design/SkinManager.cpp         Public/Design/SkinManager.h
            Private/Design/AccessibilityState.cpp  Public/Design/AccessibilityState.h
            Private/Design/DynamicColourTheme.cpp  Public/Design/DynamicColourTheme.h
            Private/Platform/MobilePlatform.cpp    Public/Platform/MobilePlatform.h
            Private/Platform/LinkInbox.cpp         Public/Platform/LinkInbox.h
            Private/Shell/WindowChrome.cpp         Public/Shell/WindowChrome.h
            Private/Shell/UiStallWatchdog.cpp      Public/Shell/UiStallWatchdog.h
            Private/Shell/StartupInfo.cpp          Public/Shell/StartupInfo.h
            Private/Shell/StartupIncubation.cpp    Public/Shell/StartupIncubation.h
            Private/Shell/ExternalUrlGuard.cpp     Public/Shell/ExternalUrlGuard.h
            Private/Platform/WindowsIntegration.cpp Public/Platform/WindowsIntegration.h
            Private/Lyrics/LyricsBackend.cpp       Public/Lyrics/LyricsBackend.h
            Private/Lyrics/LyricsModel.cpp         Public/Lyrics/LyricsModel.h
            Private/Lyrics/ShareCardRenderer.cpp   Public/Lyrics/ShareCardRenderer.h
            Private/Visualizer/AudioVisualizer.cpp Public/Visualizer/AudioVisualizer.h
                                                   Public/Lyrics/ShareSheet.h
        QML_FILES
            qml/Main.qml
            qml/design/Artwork.qml
            qml/design/Button.qml
            qml/design/Card.qml
            qml/design/CardGrid.qml
            qml/design/CardMenu.qml
            qml/design/Chip.qml
            qml/design/ContextMenu.qml
            qml/design/Dialog.qml
            qml/design/DragReorder.qml
            qml/design/EmptyState.qml
            qml/design/ErrorState.qml
            qml/design/FocusRing.qml
            qml/design/HexField.qml
            qml/design/Icon.qml
            qml/design/IconButton.qml
            qml/design/InfoButton.qml
            qml/design/ItemMenus.qml
            qml/design/Label.qml
            qml/design/MenuHost.qml
            qml/design/MoodTile.qml
            qml/design/MenuItem.qml
            qml/design/MenuSeparator.qml
            qml/design/PlaylistPicker.qml
            qml/design/SearchField.qml
            qml/design/SegmentedControl.qml
            qml/design/Select.qml
            qml/design/ShelfCarousel.qml
            qml/design/Skeleton.qml
            qml/design/Slider.qml
            qml/design/Spinner.qml
            qml/design/Surface.qml
            qml/design/TabBar.qml
            qml/design/TextField.qml
            qml/design/ToastHost.qml
            qml/design/Toggle.qml
            qml/design/ToolTip.qml
            qml/design/TrackMenu.qml
            qml/design/TrackRow.qml
            qml/pages/HistoryPage.qml
            qml/pages/AssistantPage.qml
            qml/pages/LinerNotesPage.qml
            qml/pages/LinerNotesCard.qml
            qml/pages/AiPage.qml
            qml/ai/ConsentDialog.qml
            qml/ai/PairingDialog.qml

            qml/design/TrackShelf.qml
            qml/pages/ArtistPage.qml
            qml/pages/ChartsPage.qml
            qml/pages/ExplorePage.qml
            qml/player/ArtistLinks.qml
            qml/player/BackgroundToggle.qml
            qml/player/FullScreenPlayer.qml
            qml/player/MiniPlayer.qml
            qml/player/NowPlaying.qml
            qml/player/PlayerUi.qml
            qml/player/QueueList.qml
            qml/player/QueuePanel.qml
            qml/player/SaveQueueDialog.qml
            qml/player/SeekBar.qml
            qml/player/TransportControls.qml
            qml/pages/LibraryPage.qml
            qml/pages/PlaceholderPage.qml
            qml/pages/SettingsPage.qml
            qml/pages/MigratePage.qml
            qml/pages/GuideStep.qml
            qml/pages/ShelfPage.qml
            qml/pages/SearchPage.qml
            qml/pages/ThemesPage.qml
            qml/pages/TrackListPage.qml
            qml/shell/AccountMenu.qml
            qml/shell/AppShell.qml
            qml/shell/AutoScroll.qml
            qml/shell/Banner.qml
            qml/shell/NavItem.qml
            qml/shell/PagePlaceholder.qml
            qml/shell/PlayerBar.qml
            qml/shell/Router.qml
            qml/shell/SearchSuggestions.qml
            qml/shell/StartupSplash.qml
            qml/shell/Sidebar.qml
            qml/shell/TitleBar.qml
            qml/shell/WindowButton.qml
            qml/lyrics/FullScreenLyrics.qml
            qml/lyrics/GapDots.qml
            qml/lyrics/LyricsBackdrop.qml
            qml/lyrics/LyricsLine.qml
            qml/lyrics/LyricsView.qml
            qml/lyrics/ShareCard.qml
            qml/lyrics/SharePanel.qml
            qml/jam/JamPage.qml
            qml/jam/JamPill.qml
            qml/jam/JamButton.qml
            qml/jam/JamChatDrawer.qml
            qml/jam/JamReactionLayer.qml
            qml/connect/ConnectButton.qml
            qml/connect/ConnectPanel.qml
            qml/connect/PairingView.qml
            qml/connect/QrView.qml
            qml/connect/PlayingOnBar.qml
            qml/visualizer/VisualizerBackground.qml
            qml/visualizer/CoverBackdrop.qml
            qml/visualizer/FullScreenBackground.qml
            # The phone UI (14.5, docs/ui/MOBILE_UX.md): its own components over the same Theme.
            qml/mobile/MAboutPage.qml
            qml/mobile/MAccountSheet.qml
            qml/mobile/MApp.qml
            qml/mobile/MArtwork.qml
            qml/mobile/MBanner.qml
            qml/mobile/MBottomSheet.qml
            qml/mobile/MBrowsePage.qml
            qml/mobile/MButton.qml
            qml/mobile/MCard.qml
            qml/mobile/MChip.qml
            qml/mobile/MChoiceSheet.qml
            qml/mobile/MSleepTimerSheet.qml
            qml/mobile/MConfirmSheet.qml
            qml/mobile/MContextSheet.qml
            qml/mobile/MDemoContent.qml
            qml/mobile/MDemoListening.qml
            qml/mobile/MDemoPlayer.qml
            qml/mobile/MDetailPage.qml
            qml/mobile/MErrorState.qml
            qml/mobile/MFirstRun.qml
            qml/mobile/MHistoryPage.qml
            qml/mobile/MHomePage.qml
            qml/mobile/MIconButton.qml
            qml/mobile/MLibraryPage.qml
            qml/mobile/MLinerNotesPage.qml
            qml/mobile/MLinkIntake.qml
            qml/mobile/MListRow.qml
            qml/mobile/MLyricsCard.qml
            qml/mobile/MLyricsScreen.qml
            qml/mobile/MMain.qml
            qml/mobile/MMenuHost.qml
            qml/mobile/MMiniPlayer.qml
            qml/mobile/MMoodTile.qml
            qml/mobile/MNavBar.qml
            qml/mobile/MNavRail.qml
            qml/mobile/MNavigator.qml
            qml/mobile/MNowPlaying.qml
            qml/mobile/MOverlays.qml
            qml/mobile/MOffline.qml
            qml/mobile/MDownloadRing.qml
            qml/mobile/MPage.qml
            qml/mobile/MPageStack.qml
            qml/mobile/MPlayerSource.qml
            qml/mobile/MPullToRefresh.qml
            qml/mobile/MQuickPicks.qml
            qml/mobile/MQueueRow.qml
            qml/mobile/MQueueSheet.qml
            qml/mobile/MSearchField.qml
            qml/mobile/MSearchPage.qml
            qml/mobile/MSeekBar.qml
            qml/mobile/MSegmented.qml
            qml/mobile/MSessionPill.qml
            qml/mobile/MSettingsHeader.qml
            qml/mobile/MSettingsPage.qml
            qml/mobile/MSettingsSectionPage.qml
            qml/mobile/MShelf.qml
            qml/mobile/MShelfRow.qml
            qml/mobile/MShelvesView.qml
            qml/mobile/MShell.qml
            qml/mobile/MSnackbar.qml
            qml/mobile/MStateLayer.qml
            qml/mobile/MSwipeRow.qml
            qml/mobile/MSwitch.qml
            qml/mobile/MText.qml
            qml/mobile/MThemeSheet.qml
            qml/mobile/MThemesPage.qml
            qml/mobile/MTokens.qml
            qml/mobile/MTopAppBar.qml
            qml/mobile/MUpNextPeek.qml
            qml/mobile/MVelocity.qml
            qml/mobile/MobilePreview.qml
            # 14.6.3 / 14.6.4: Library, playlist and album, artist, "See all", Add to playlist.
            qml/mobile/MAddToPlaylistSheet.qml
            qml/mobile/MArtistPage.qml
            qml/mobile/MCollectionPage.qml
            qml/mobile/MEmptyState.qml
            qml/mobile/MLibraryFixtures.qml
            qml/mobile/MOptionSheet.qml
            qml/mobile/MPageSheet.qml
            qml/mobile/MPlaylistEditSheet.qml
            qml/mobile/MSeeAllPage.qml
            qml/mobile/MSkeletonRows.qml
            qml/mobile/MTextField.qml
        RESOURCES
            qml/design/icons/add.svg
            qml/design/icons/assistant.svg
            qml/design/icons/liner-notes.svg
            qml/design/icons/copy.svg
            qml/design/icons/fullscreen-exit.svg
            qml/design/icons/fullscreen.svg
            qml/design/icons/image.svg
            qml/design/icons/info.svg
            qml/design/icons/remove.svg
            qml/design/icons/select.svg
            qml/design/icons/sidebar.svg
            qml/design/icons/palette.svg
            qml/design/icons/visualizer.svg
            qml/design/icons/jam.svg
            qml/design/icons/devices.svg
            qml/design/icons/phone.svg
            qml/design/icons/computer.svg
            qml/design/icons/text-size.svg
            qml/design/icons/album.svg
            qml/design/icons/arrow-back.svg
            qml/design/icons/arrow-forward.svg
            qml/design/icons/check.svg
            qml/design/icons/chevron-down.svg
            qml/design/icons/chevron-left.svg
            qml/design/icons/chevron-right.svg
            qml/design/icons/chevron-up.svg
            qml/design/icons/close.svg
            qml/design/icons/download.svg
            qml/design/icons/drag.svg
            qml/design/icons/downloaded.svg
            qml/design/icons/explicit.svg
            qml/design/icons/explore.svg
            qml/design/icons/folder.svg
            qml/design/icons/history.svg
            qml/design/icons/home.svg
            qml/design/icons/library.svg
            qml/design/icons/link.svg
            qml/design/icons/lyrics.svg
            qml/design/icons/mini-player.svg
            qml/design/icons/more.svg
            qml/design/icons/offline.svg
            qml/design/icons/pause.svg
            qml/design/icons/person.svg
            qml/design/icons/play-next.svg
            qml/design/icons/play.svg
            qml/design/icons/playlist-add.svg
            qml/design/icons/queue.svg
            qml/design/icons/radio.svg
            qml/design/icons/repeat-one.svg
            qml/design/icons/repeat.svg
            qml/design/icons/search.svg
            qml/design/icons/settings.svg
            qml/design/icons/share.svg
            qml/design/icons/shuffle.svg
            qml/design/icons/skip-next.svg
            qml/design/icons/skip-previous.svg
            qml/design/icons/speaker.svg
            qml/design/icons/thumb-down-filled.svg
            qml/design/icons/thumb-down.svg
            qml/design/icons/thumb-up-filled.svg
            qml/design/icons/thumb-up.svg
            qml/design/icons/volume-mute.svg
            qml/design/icons/volume.svg
            qml/design/icons/warning.svg
            qml/design/icons/window-close.svg
            qml/design/icons/window-maximize.svg
            qml/design/icons/window-minimize.svg
            qml/design/icons/window-restore.svg
            qml/design/icons/edit.svg
            qml/design/icons/grid-view.svg
            qml/design/icons/list-view.svg
            qml/design/icons/sort.svg
            qml/design/icons/sleep-timer.svg
            resources/themes/amoled.json
            resources/themes/catppuccin_mocha.json
            resources/themes/daylight.json
            resources/themes/nord.json
)
# Fragment shaders: the lyrics background and "mesh still" share card (meshgradient, 8.4.1,
# 8.5.2), the brand mark and the four visualizer styles, compiled to .qsb at build time by Qt's own qsb (Qt ShaderTools, build-time only; ADR-0044).
qt_add_shaders(ytm_ui "ytm_ui_shaders"
        PREFIX "/qt/qml/YtmDesktop"
        FILES shaders/meshgradient.frag shaders/brandmark.frag
              # Visualizer background styles (UI polish 2026-11-27, ADR-0161): one uniform block, build-time only.
              shaders/visualizer_aurora.frag shaders/visualizer_bars.frag shaders/visualizer_radial.frag shaders/visualizer_waves.frag)
# AI access over MCP and the Spotify move are desktop-only (ADR-0262): their engine halves are
# compiled out on Android, so the APK's UI leaves their bridges out too (ADR-0326).
if (NOT ANDROID)
    target_sources(ytm_ui PRIVATE
            Private/Bridge/MigrationBridge.cpp     Public/Bridge/MigrationBridge.h
            Private/Bridge/AiBridge.cpp            Public/Bridge/AiBridge.h)
endif ()
# The phone shell's system calls (ADR-0281): the JNI AndroidUi on Android (ADR-0325); everything
# else (the desktop preview, the QML tests) gets the no-op one.
if (ANDROID)
    target_sources(ytm_ui PRIVATE Private/Platform/Android/MobilePlatformAndroid.cpp)
else ()
    target_sources(ytm_ui PRIVATE Private/Platform/Desktop/MobilePlatformDesktop.cpp)
endif ()
# The Windows share sheet (8.6.2) is platform code; other systems get a stub.
if (WIN32)
    target_sources(ytm_ui PRIVATE Private/Lyrics/Platform/Win/ShareSheetWin.cpp)
    target_link_libraries(ytm_ui PRIVATE windowsapp)
else ()
    target_sources(ytm_ui PRIVATE Private/Lyrics/Platform/ShareSheetStub.cpp)
endif ()

# The repo root for our "app/Public/..." includes, plus every Public/ folder that holds a
# QML_ELEMENT header: qmltyperegistrar's generated code includes those by bare file name.
target_include_directories(ytm_ui PUBLIC ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/Public/Bridge ${CMAKE_CURRENT_SOURCE_DIR}/Public/Models
        ${CMAKE_CURRENT_SOURCE_DIR}/Public/Design ${CMAKE_CURRENT_SOURCE_DIR}/Public/Shell ${CMAKE_CURRENT_SOURCE_DIR}/Public/Platform ${CMAKE_CURRENT_SOURCE_DIR}/Public/Lyrics
        ${CMAKE_CURRENT_SOURCE_DIR}/Public/Visualizer)
# Phase 9 Windows integration: portable logic (unit-tested) plus the Win32/WinRT pieces (ADR-0047).
target_sources(ytm_ui PRIVATE
        Private/Platform/LinkRouter.cpp        Public/Platform/LinkRouter.h
        Private/Platform/LinkIntake.cpp        Public/Platform/LinkIntake.h
        Private/Platform/LaunchArguments.cpp   Public/Platform/LaunchArguments.h
        Private/Platform/HotkeyChord.cpp       Public/Platform/HotkeyChord.h
        Private/Platform/DiscordFrame.cpp      Public/Platform/DiscordFrame.h
        Private/Platform/MediaSessionState.cpp Public/Platform/MediaSessionState.h
        Private/Platform/SystemAccessibility.cpp Public/Platform/SystemAccessibility.h)
if (WIN32)
    target_sources(ytm_ui PRIVATE
            Private/Platform/Win/MessageWindow.cpp     Public/Platform/Win/MessageWindow.h
            Private/Platform/Win/SingleInstance.cpp    Public/Platform/Win/SingleInstance.h
            Private/Platform/Win/ShellRegistration.cpp Public/Platform/Win/ShellRegistration.h
            Private/Platform/Win/SmtcSession.cpp       Public/Platform/Win/SmtcSession.h
            Private/Platform/Win/TrayIcon.cpp          Public/Platform/Win/TrayIcon.h
            Private/Platform/Win/GlobalHotkeys.cpp     Public/Platform/Win/GlobalHotkeys.h
            Private/Platform/Win/TaskbarButton.cpp     Public/Platform/Win/TaskbarButton.h
            Private/Platform/Win/DiscordPresence.cpp   Public/Platform/Win/DiscordPresence.h)
    # M9-06: DiscordPresence checks the pipe server's Authenticode signer (OS libraries,
    # delay-loaded from System32 through YTM_DELAYLOAD_SYSTEM_DLLS on ytm_engine).
    target_link_libraries(ytm_ui PRIVATE wintrust crypt32)
    # C++/WinRT headers from the Windows SDK are large; /bigobj for the one file that uses them.
    set_source_files_properties(Private/Platform/Win/SmtcSession.cpp PROPERTIES COMPILE_OPTIONS "/bigobj")
endif ()
if (ANDROID)
    # One engine per process (ADR-0286, ADR-0326): the UI links to libytm_engine.so (target from
    # app/android), never a second static copy; it takes only the engine's headers and definitions.
    target_link_libraries(ytm_ui PUBLIC "$<COMPILE_ONLY:ytm_engine>" ytm_engine_shared Qt6::Quick Qt6::Network log)
else ()
    target_link_libraries(ytm_ui PUBLIC ytm_engine Qt6::Quick Qt6::Network)
endif ()
if (WIN32)
    # M9-08: WindowChrome's dwmapi.dll isn't a KnownDLL; delay-loaded from System32 like the engine's (engine/CMakeLists.txt).
    target_link_options(ytm_ui INTERFACE /DELAYLOAD:dwmapi.dll)
endif ()
if (MSVC)
    target_compile_options(ytm_ui PRIVATE /wd4702)
endif ()

# Brand images for the tray, the window icon and the startup animation (png is built into QtGui).
qt_add_resources(ytm_ui "ytm_brand"
        PREFIX "/qt/qml/YtmDesktop"
        FILES
            resources/brand/unrecorded.svg
            # The share card's logo mark (8.5, ADR-0178), in the card's ink.
            resources/brand/unrecorded-mono.svg
            resources/brand/unrecorded-mono-white.svg
            resources/brand/icon-256.png
            resources/brand/tray-16.png
            resources/brand/tray-20.png
            resources/brand/tray-24.png
            resources/brand/tray-32.png
            resources/brand/tray-40.png
            resources/brand/tray-48.png
            resources/brand/tray-64.png)

# Android: only the UI module; app/android links it into the APK's Qt library (ADR-0326).
if (ANDROID)
    return()
endif ()

qt_add_executable(ytm-desktop WIN32 Private/Main.cpp)
# Our own manifest (identity, long paths, segment heap for 9.7.2); Qt skips its template when a
# target lists a .manifest source.
if (WIN32)
    configure_file(resources/Unrecorded.exe.manifest.in ${CMAKE_CURRENT_BINARY_DIR}/Unrecorded.exe.manifest @ONLY)
    target_sources(ytm-desktop PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/Unrecorded.exe.manifest)
endif ()
target_link_libraries(ytm-desktop PRIVATE ytm_ui ytm_uiplugin)
# Release builds compile out the development-only environment switches (YTM_DEV_NATIVE_ONLY,
# ADR-0161): a signed-out user must not be able to skip the fallback player (ADR-0017).
target_compile_definitions(ytm-desktop PRIVATE $<$<BOOL:${YTM_RELEASE_BUILD}>:YTM_RELEASE_BUILD_FLAG>)
# The target keeps its working name; the file users see is Unrecorded.exe.
set_target_properties(ytm-desktop PROPERTIES OUTPUT_NAME Unrecorded)

# --- Brand and version stamping (9.10.5, 9.11.2) ---
# The icon and VERSIONINFO resource, numbers from project(VERSION). Assets come from
# tools/brand/make_brand.py (one geometry for the SVGs, PNGs, .ico and installer art).
if (WIN32)
    set(YTM_BRAND_ICO "${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/unrecorded.ico")
    if (YTM_RELEASE_BUILD)
        set(YTM_RC_PRODUCT_VERSION "${PROJECT_VERSION}")
        set(YTM_RC_FILEFLAGS "0x0L")
    else ()
        set(YTM_RC_PRODUCT_VERSION "${PROJECT_VERSION}-dev")
        set(YTM_RC_FILEFLAGS "VS_FF_PRERELEASE")
    endif ()
    configure_file(resources/Unrecorded.rc.in ${CMAKE_CURRENT_BINARY_DIR}/Unrecorded.rc @ONLY)
    target_sources(ytm-desktop PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/Unrecorded.rc)
    set_property(SOURCE ${CMAKE_CURRENT_BINARY_DIR}/Unrecorded.rc APPEND PROPERTY OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/unrecorded.ico)
endif ()

# Deploy Qt next to the exe after every build, exactly as the installer will. HardenProcess()
# removes PATH and the CWD from DLL search, so a dev run must not depend on Qt's bin folder
# being on PATH (Phase 0 finding: QML plugins failed to load their dependencies otherwise).
get_target_property(_ytmQmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_ytmQtBin "${_ytmQmake}" DIRECTORY)
find_program(YTM_WINDEPLOYQT windeployqt HINTS "${_ytmQtBin}" NO_DEFAULT_PATH REQUIRED)
# Image decoders are attack surface (M6, docs/BUILD.md): ship only qjpeg, qwebp and qsvg (our own
# icons; network artwork never reaches it, DecodeImage only takes jpeg/png/webp). png is built in.
# No QML debugger/profiler plugins (qmltooling) either.
set(YTM_DEPLOY_EXCLUDES --exclude-plugins qgif,qico,qtga,qtiff,qwbmp,qicns,qpdf --skip-plugin-types qmltooling)
# windeployqt never deletes: remove decoders an older build deployed, so excluded means absent.
set(_ytmBannedPlugins "")
foreach (_ytmP IN ITEMS qgif qico qtga qtiff qwbmp qicns qpdf)
    list(APPEND _ytmBannedPlugins imageformats/${_ytmP}.dll imageformats/${_ytmP}d.dll)
endforeach ()
# Adds the "remove banned plugins" post-build step to a deployed target.
function(ytm_remove_banned_plugins Target)
    add_custom_command(TARGET ${Target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E rm -f ${_ytmBannedPlugins}
            COMMAND ${CMAKE_COMMAND} -E rm -rf qmltooling
            WORKING_DIRECTORY $<TARGET_FILE_DIR:${Target}>
            VERBATIM)
endfunction ()
add_custom_command(TARGET ytm-desktop POST_BUILD
        COMMAND "${YTM_WINDEPLOYQT}" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml"
                --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime ${YTM_DEPLOY_EXCLUDES}
                $<IF:$<CONFIG:Debug>,--debug,--release>
                "$<TARGET_FILE:ytm-desktop>"
        COMMENT "windeployqt: deploying Qt runtime next to Unrecorded.exe"
        VERBATIM)
ytm_remove_banned_plugins(ytm-desktop)

# The engine runs the JS sandbox from the executable's folder (installed layout).
add_dependencies(ytm-desktop ytm-jsbox)
add_custom_command(TARGET ytm-desktop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ytm-jsbox> $<TARGET_FILE_DIR:ytm-desktop>/
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different $<TARGET_FILE_DIR:ytm-jsbox>/ejs $<TARGET_FILE_DIR:ytm-desktop>/ejs
        VERBATIM)

# The phone shell in a phone-sized desktop window (14.5, ADR-0285): for trying the mobile UI and
# for its screenshots before there is an Android build. A development tool: never in a release
# build and never packaged (tools/package.ps1 copies only the app's own executables). It runs on
# made-up content in a throwaway profile, never the user's.
if (NOT YTM_RELEASE_BUILD)
    qt_add_executable(ytm-mobile-preview WIN32 Private/MobilePreviewMain.cpp)
    target_link_libraries(ytm-mobile-preview PRIVATE ytm_ui ytm_uiplugin)
    # Its made-up pages (ADR-0300): the real page models read them because there is no engine.
    qt_add_resources(ytm-mobile-preview "mobile_preview_fixtures" PREFIX "/mobile-preview"
            BASE "${PROJECT_SOURCE_DIR}/tests/fixtures/mobile" FILES "${PROJECT_SOURCE_DIR}/tests/fixtures/mobile/pages.json")
    add_dependencies(ytm-mobile-preview ytm-desktop) # same folder, deployed by ytm-desktop's windeployqt
    if (MSVC)
        target_compile_options(ytm-mobile-preview PRIVATE /wd4702)
    endif ()
endif ()

# Bridge/model tests (QtTest), no QML engine and no network.
find_package(Qt6 6.12 QUIET COMPONENTS Test)
if (Qt6Test_FOUND AND YTM_BUILD_TESTS)
    qt_add_executable(ytm_app_tests ${PROJECT_SOURCE_DIR}/tests/app/AppBridgeTests.cpp)
    target_link_libraries(ytm_app_tests PRIVATE ytm_ui Qt6::Test)
    target_compile_definitions(ytm_app_tests PRIVATE YTM_APP_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    if (MSVC)
        target_compile_options(ytm_app_tests PRIVATE /wd4702)
    endif ()
    # Same Qt runtime next to the test exe as for the app (HardenProcess-free, but keep it uniform).
    add_custom_command(TARGET ytm_app_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime --no-quick-import ${YTM_DEPLOY_EXCLUDES}
                    $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_app_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_app_tests)
    add_test(NAME ytm_app_tests COMMAND ytm_app_tests)
    set_tests_properties(ytm_app_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")

    # Phase 7 page models (playlist/album, artist, charts): their own runner, same deployment.
    qt_add_executable(ytm_page_tests ${PROJECT_SOURCE_DIR}/tests/app/PageModelTests.cpp)
    target_link_libraries(ytm_page_tests PRIVATE ytm_ui Qt6::Test)
    if (MSVC)
        target_compile_options(ytm_page_tests PRIVATE /wd4702)
    endif ()
    add_custom_command(TARGET ytm_page_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime --no-quick-import ${YTM_DEPLOY_EXCLUDES}
                    $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_page_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_page_tests)
    add_test(NAME ytm_page_tests COMMAND ytm_page_tests)
    set_tests_properties(ytm_page_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")

    # Phase 9 Windows integration: link parsing, argument validation, hotkeys, Discord frames,
    # SMTC state mapping, the registry writer (scratch key) and single-instance forwarding.
    qt_add_executable(ytm_platform_tests ${PROJECT_SOURCE_DIR}/tests/app/PlatformTests.cpp
            ${PROJECT_SOURCE_DIR}/tests/app/SmtcProbe.cpp ${PROJECT_SOURCE_DIR}/tests/app/SmtcProbe.h)
    set_source_files_properties(${PROJECT_SOURCE_DIR}/tests/app/SmtcProbe.cpp TARGET_DIRECTORY ytm_platform_tests PROPERTIES COMPILE_OPTIONS "/bigobj")
    target_link_libraries(ytm_platform_tests PRIVATE ytm_ui Qt6::Test)
    add_dependencies(ytm_platform_tests ytm_shell_tests) # windeployqt runs one at a time
    if (MSVC)
        target_compile_options(ytm_platform_tests PRIVATE /wd4702)
    endif ()
    add_custom_command(TARGET ytm_platform_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime --no-quick-import ${YTM_DEPLOY_EXCLUDES}
                    $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_platform_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_platform_tests)
    add_test(NAME ytm_platform_tests COMMAND ytm_platform_tests)
    set_tests_properties(ytm_platform_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")

    # 14.2.4: links and shared text from Android intents, run over the link corpus (ADR-0320).
    # Same folder as ytm_platform_tests, so it reuses that windeployqt run.
    qt_add_executable(ytm_link_tests ${PROJECT_SOURCE_DIR}/tests/app/LinkIntakeTests.cpp)
    target_link_libraries(ytm_link_tests PRIVATE ytm_ui Qt6::Test)
    target_compile_definitions(ytm_link_tests PRIVATE YTM_LINK_CORPUS_DIR="${PROJECT_SOURCE_DIR}/tests/fuzz/corpus/links")
    add_dependencies(ytm_link_tests ytm_platform_tests)
    if (MSVC)
        target_compile_options(ytm_link_tests PRIVATE /wd4702)
    endif ()
    add_test(NAME ytm_link_tests COMMAND ytm_link_tests)
    set_tests_properties(ytm_link_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")

    # Shell pieces that need a real window (WindowChrome's native filter).
    qt_add_executable(ytm_shell_tests ${PROJECT_SOURCE_DIR}/tests/app/ShellTests.cpp)
    target_link_libraries(ytm_shell_tests PRIVATE ytm_ui Qt6::Test)
    add_dependencies(ytm_shell_tests ytm_page_tests) # windeployqt runs one at a time
    add_custom_command(TARGET ytm_shell_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime --no-quick-import ${YTM_DEPLOY_EXCLUDES}
                    $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_shell_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_shell_tests)
    add_test(NAME ytm_shell_tests COMMAND ytm_shell_tests)
    set_tests_properties(ytm_shell_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home")

    # Lyrics model, share-card fit and renderer, golden image (8.4 to 8.6). Needs a real window.
    qt_add_executable(ytm_lyrics_tests ${PROJECT_SOURCE_DIR}/tests/app/LyricsTests.cpp)
    target_link_libraries(ytm_lyrics_tests PRIVATE ytm_ui ytm_uiplugin Qt6::Test)
    target_compile_definitions(ytm_lyrics_tests PRIVATE YTM_GOLDEN_DIR="${PROJECT_SOURCE_DIR}/tests/fixtures/golden")
    if (MSVC)
        target_compile_options(ytm_lyrics_tests PRIVATE /wd4702)
    endif ()
    add_dependencies(ytm_lyrics_tests ytm_shell_tests) # windeployqt runs one at a time
    add_custom_command(TARGET ytm_lyrics_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --no-translations --no-system-d3d-compiler
                    --no-opengl-sw --no-compiler-runtime ${YTM_DEPLOY_EXCLUDES} $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_lyrics_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_lyrics_tests)
    add_test(NAME ytm_lyrics_tests COMMAND ytm_lyrics_tests)
    set_tests_properties(ytm_lyrics_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home" TIMEOUT 120)

    # Assistant bridge, Liner Notes model and story-card layout (13.7, 13.8). The fake provider is
    # a loopback socket (ws2_32). The export test skips when no window can be exposed.
    qt_add_executable(ytm_assistant_ui_tests ${PROJECT_SOURCE_DIR}/tests/app/AssistantUiTests.cpp)
    target_link_libraries(ytm_assistant_ui_tests PRIVATE ytm_ui ytm_uiplugin Qt6::Test ws2_32)
    if (MSVC)
        target_compile_options(ytm_assistant_ui_tests PRIVATE /wd4702)
    endif ()
    add_dependencies(ytm_assistant_ui_tests ytm_lyrics_tests) # windeployqt runs one at a time
    add_custom_command(TARGET ytm_assistant_ui_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --no-translations --no-system-d3d-compiler
                    --no-opengl-sw --no-compiler-runtime ${YTM_DEPLOY_EXCLUDES} $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_assistant_ui_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_assistant_ui_tests)
    add_test(NAME ytm_assistant_ui_tests COMMAND ytm_assistant_ui_tests)
    set_tests_properties(ytm_assistant_ui_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home" TIMEOUT 120)
    # 13.5/13.6/13.9: the AI consent, pairing and activity UI through its bridge (Qt DLLs are
    # already deployed in this folder by the test targets above).
    qt_add_executable(ytm_ai_tests ${PROJECT_SOURCE_DIR}/tests/app/AiBridgeTests.cpp)
    target_link_libraries(ytm_ai_tests PRIVATE ytm_ui Qt6::Test)
    if (MSVC)
        target_compile_options(ytm_ai_tests PRIVATE /wd4702)
    endif ()
    add_dependencies(ytm_ai_tests ytm_lyrics_tests)
    add_test(NAME ytm_ai_tests COMMAND ytm_ai_tests)
    set_tests_properties(ytm_ai_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home" TIMEOUT 120)
    # Visualizer background (UI polish 2026-11-27): model, every style's shader, motion off,
    # screenshots and frame timing. Needs a real window.
    qt_add_executable(ytm_visualizer_tests ${PROJECT_SOURCE_DIR}/tests/app/VisualizerTests.cpp)
    target_link_libraries(ytm_visualizer_tests PRIVATE ytm_ui ytm_uiplugin Qt6::Test)
    if (MSVC)
        target_compile_options(ytm_visualizer_tests PRIVATE /wd4702)
    endif ()
    add_dependencies(ytm_visualizer_tests ytm_assistant_ui_tests) # windeployqt runs one at a time
    add_custom_command(TARGET ytm_visualizer_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --no-translations --no-system-d3d-compiler
                    --no-opengl-sw --no-compiler-runtime ${YTM_DEPLOY_EXCLUDES} $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_visualizer_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_visualizer_tests)
    add_test(NAME ytm_visualizer_tests COMMAND ytm_visualizer_tests)
    set_tests_properties(ytm_visualizer_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home" TIMEOUT 120)
endif ()

# Frame evidence for cached pages (ADR-0188): a real ShelfPage in a window, frames grabbed and
# compared across opening, an identical refresh and a changed one. Needs a real window.
if (Qt6Test_FOUND AND YTM_BUILD_TESTS)
    qt_add_executable(ytm_page_frame_tests ${PROJECT_SOURCE_DIR}/tests/app/PageFrameTests.cpp)
    target_link_libraries(ytm_page_frame_tests PRIVATE ytm_ui ytm_uiplugin Qt6::Test)
    if (MSVC)
        target_compile_options(ytm_page_frame_tests PRIVATE /wd4702)
    endif ()
    add_dependencies(ytm_page_frame_tests ytm_visualizer_tests) # windeployqt runs one at a time
    add_custom_command(TARGET ytm_page_frame_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --no-translations --no-system-d3d-compiler
                    --no-opengl-sw --no-compiler-runtime ${YTM_DEPLOY_EXCLUDES} $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_page_frame_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_page_frame_tests)
    add_test(NAME ytm_page_frame_tests COMMAND ytm_page_frame_tests)
    set_tests_properties(ytm_page_frame_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home" TIMEOUT 120)
endif ()

# QML tests (Qt Quick Test): components, router, window chrome against the real module.
find_package(Qt6 6.12 QUIET COMPONENTS QuickTest)
if (Qt6QuickTest_FOUND AND YTM_BUILD_TESTS)
    qt_add_executable(ytm_qml_tests ${PROJECT_SOURCE_DIR}/tests/qml/QuickTestMain.cpp)
    target_link_libraries(ytm_qml_tests PRIVATE ytm_ui ytm_uiplugin Qt6::QuickTest)
    target_compile_definitions(ytm_qml_tests PRIVATE QUICK_TEST_SOURCE_DIR="${PROJECT_SOURCE_DIR}/tests/qml"
            YTM_MOBILE_FIXTURES="${PROJECT_SOURCE_DIR}/tests/fixtures/mobile/pages.json") # ADR-0300
    add_dependencies(ytm_qml_tests ytm-desktop) # windeployqt into the same folder: one at a time
    if (MSVC)
        target_compile_options(ytm_qml_tests PRIVATE /wd4702)
    endif ()
    add_custom_command(TARGET ytm_qml_tests POST_BUILD
            COMMAND "${YTM_WINDEPLOYQT}" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --no-translations --no-system-d3d-compiler
                    --no-opengl-sw --no-compiler-runtime ${YTM_DEPLOY_EXCLUDES} $<IF:$<CONFIG:Debug>,--debug,--release> "$<TARGET_FILE:ytm_qml_tests>"
            VERBATIM)
    ytm_remove_banned_plugins(ytm_qml_tests)
    add_test(NAME ytm_qml_tests COMMAND ytm_qml_tests) # real windows platform (windeployqt ships only that one)
    set_tests_properties(ytm_qml_tests PROPERTIES ENVIRONMENT "YTM_TEST_HOME_ROOT=${CMAKE_CURRENT_BINARY_DIR}/test-home" TIMEOUT 900) # about 290 tests: about 9 min in a debug build
endif ()

if (MSVC)
    # C4702 (unreachable code) fires inside Qt's own inline headers (qvariant.h, qjsengine.h)
    # at code generation, where /external:W0 can't suppress it. Ours would also be hidden,
    # so the engine (which doesn't include Qt) keeps the warning on.
    target_compile_options(ytm-desktop PRIVATE /wd4702)
endif ()

# Every app test runner keeps away from the real profile when run by hand (tests/common/TestHomeGuard.cpp).
# Under ctest each process gets its own home below YTM_TEST_HOME_ROOT (ADR-0214).
foreach (TestTarget ytm_app_tests ytm_page_tests ytm_platform_tests ytm_shell_tests ytm_lyrics_tests ytm_assistant_ui_tests ytm_ai_tests ytm_visualizer_tests
         ytm_page_frame_tests ytm_qml_tests)
    if (TARGET ${TestTarget})
        target_sources(${TestTarget} PRIVATE ${PROJECT_SOURCE_DIR}/tests/common/TestHomeGuard.cpp)
    endif ()
endforeach ()

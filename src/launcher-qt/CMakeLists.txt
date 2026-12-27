# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
cmake_minimum_required(VERSION 3.21)
project(inkypaint_launcher VERSION 1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

find_package(Qt6 6.6 REQUIRED COMPONENTS Gui Network Qml Quick QuickControls2 Widgets)
qt_standard_project_setup(REQUIRES 6.5)

qt_add_executable(inkypaint WIN32
    main.cpp
    tray.cpp tray.h
    overlayhost.cpp overlayhost.h
    overlayinput.cpp overlayinput.h
    overlaymodel.cpp overlaymodel.h
    ../../dm/pc/overlay/overlay_shm.h
    inkpaint.cpp inkpaint.h
    launchersettings.cpp launchersettings.h
    game.cpp game.h
    inifile.cpp inifile.h
    keynames.cpp keynames.h
    gamesettings.cpp gamesettings.h
    stickcalibration.cpp stickcalibration.h
    preparer.cpp preparer.h
    grid0.cpp grid0.h
    grid0patches.cpp grid0patches.h ed25519.cpp ed25519.h
    modfiles.cpp modfiles.h
    modsmodel.cpp modsmodel.h
    onlinemodel.cpp onlinemodel.h
    appmodel.cpp appmodel.h
    discordipc.h discordpresence.cpp discordpresence.h
    presencescene.cpp presencescene.h
    presencemodel.cpp presencemodel.h
    updater.cpp updater.h
    shortcutsmodel.cpp shortcutsmodel.h
    scarlet_migration.cpp scarlet_migration.h
    translator.cpp translator.h)
# The stick calibration math and file format, shared with the runtime unchanged
# (dm/pc/aot/runtime/stick_calibration.{h,cpp}); collected here, applied there.
target_sources(inkypaint PRIVATE
    ../../dm/pc/aot/runtime/stick_calibration.cpp
    ../../dm/pc/aot/runtime/stick_calibration.h)
target_include_directories(inkypaint PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../dm/pc/aot/runtime")

include(controller.cmake)

add_library(inkypaint-shortcuts STATIC ../launcher/Shortcuts/shortcuts.cpp)
target_include_directories(inkypaint-shortcuts PUBLIC ../launcher/Shortcuts/include)
target_link_libraries(inkypaint PRIVATE inkypaint-shortcuts)
if(WIN32)
    target_link_libraries(inkypaint-shortcuts PUBLIC ole32 uuid)
endif()

set(INKYPAINT_DISCORD_APP_ID "1566012059571982356" CACHE STRING "Discord application ID")
set(INKYPAINT_DISCORD_APP_ID_RAIDERS "" CACHE STRING "Discord Raiders application ID")
unset(INKYPAINT_VERSION CACHE)
set(INKYPAINT_VERSION "0.4.1")
target_compile_definitions(inkypaint PRIVATE
    INKYPAINT_DISCORD_APP_ID="${INKYPAINT_DISCORD_APP_ID}"
    INKYPAINT_DISCORD_APP_ID_RAIDERS="${INKYPAINT_DISCORD_APP_ID_RAIDERS}"
    INKYPAINT_VERSION="${INKYPAINT_VERSION}")

set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
file(GLOB launcher_qml_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/qml/*.qml")
foreach(qml_source IN LISTS launcher_qml_sources)
    get_filename_component(qml_name "${qml_source}" NAME)
    set_source_files_properties("${qml_source}" PROPERTIES QT_RESOURCE_ALIAS "${qml_name}")
endforeach()

qt_add_qml_module(inkypaint
    URI Inkypaint
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/qml/Inkypaint"
    QML_FILES
        qml/Main.qml qml/Theme.qml qml/PageScroll.qml qml/SmoothWheel.qml qml/Hero.qml qml/PlayPage.qml
        qml/FilesPage.qml qml/RecompileLog.qml
        qml/SettingsPage.qml qml/ControlsPage.qml qml/KeyboardMouseMap.qml qml/OnlinePage.qml qml/ModsPage.qml qml/SplatMark.qml qml/HudCard.qml qml/InkButton.qml
        qml/StickCalibrationCard.qml
        qml/InkText.qml qml/InkSwitch.qml qml/InkField.qml qml/InkChoice.qml qml/InkSlider.qml
        qml/StepBadge.qml qml/Banner.qml qml/Avatar.qml qml/InkBackdrop.qml qml/FileRow.qml
        qml/PlayerRow.qml qml/SignInCard.qml qml/PixelIcon.qml qml/HudPlate.qml qml/GlossyButtonBg.qml
        qml/OverlayPanel.qml)

set(dist "${CMAKE_CURRENT_SOURCE_DIR}/../../dist/launcher")
set_source_files_properties("${dist}/AppIcon-1024.png" PROPERTIES QT_RESOURCE_ALIAS AppIcon.png)
qt_add_resources(inkypaint assets PREFIX /inkypaint/assets BASE "${dist}"
    FILES "${dist}/splat-burst.png" "${dist}/splat-drip.png" "${dist}/splat-streak.png" "${dist}/AppIcon-1024.png"
          "${dist}/splatoon3-fan-logo.png"
          "${dist}/pixel-icons/play.png" "${dist}/pixel-icons/online.png"
          "${dist}/pixel-icons/settings.png" "${dist}/pixel-icons/files.png")

file(GLOB launcher_catalogs CONFIGURE_DEPENDS "${dist}/i18n/*.json")
if(launcher_catalogs)
    qt_add_resources(inkypaint i18n PREFIX /inkypaint/i18n BASE "${dist}/i18n" FILES ${launcher_catalogs})
endif()

target_link_libraries(inkypaint PRIVATE Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Widgets)
if(WIN32)
    target_sources(inkypaint PRIVATE inkypaint.rc)
    target_link_libraries(inkypaint PRIVATE crypt32)
    target_compile_definitions(inkypaint PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()

# The overlay reads its offscreen frames back through QRhi (<rhi/qrhi.h>,
# whose include path comes with GuiPrivate on Qt 6.6+).
find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
target_link_libraries(inkypaint PRIVATE Qt6::GuiPrivate)
# The overlay's shared memory layout, shared with the game (dm/pc/overlay).
target_include_directories(inkypaint PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../dm/pc/overlay")

install(TARGETS inkypaint RUNTIME DESTINATION .)

include(CTest)
if(BUILD_TESTING)
    add_executable(inkypaint-launcher-test tests/launcher_nxnative_test.cpp
        game.cpp game.h inifile.cpp inifile.h keynames.cpp keynames.h gamesettings.cpp gamesettings.h
        grid0.cpp grid0.h grid0patches.cpp grid0patches.h ed25519.cpp ed25519.h modfiles.cpp modfiles.h preparer.cpp preparer.h
        scarlet_migration.cpp scarlet_migration.h
        translator.cpp translator.h
        overlayinput.cpp overlayinput.h)
    target_include_directories(inkypaint-launcher-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../dm/pc/overlay")
    target_link_libraries(inkypaint-launcher-test PRIVATE Qt6::Gui Qt6::Network inkypaint-shortcuts)
    if(WIN32)
        target_link_libraries(inkypaint-launcher-test PRIVATE crypt32)
    endif()
    if(launcher_catalogs)
        qt_add_resources(inkypaint-launcher-test test_i18n PREFIX /inkypaint/i18n BASE "${dist}/i18n" FILES ${launcher_catalogs})
    endif()
    add_test(NAME launcher_nxnative COMMAND inkypaint-launcher-test)

    add_executable(inkypaint-test-controller tests/launcher_controller.cpp controllerinput.cpp focusnav.cpp)
    target_include_directories(inkypaint-test-controller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-controller PRIVATE Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 SDL3::SDL3)
    add_test(NAME launcher_controller COMMAND inkypaint-test-controller)
    set_tests_properties(launcher_controller PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
endif()

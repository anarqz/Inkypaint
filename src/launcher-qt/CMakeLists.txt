# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
#
# The inkypaint launcher for Windows (and Linux later), Qt 6 Quick: a project of its own, so the runtime's build never
# needs Qt. scripts/package-windows.sh cross-builds it from macOS or Linux with the windows preset's toolchain and
# MSYS2's Qt (scripts/windows-deps.py), QT_HOST_PATH naming a Qt of the same version for the build machine (its moc,
# rcc and QML tools). A native build needs only Qt 6.5 or later
cmake_minimum_required(VERSION 3.21)
project(inkypaint_launcher VERSION 1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
find_package(Qt6 6.5 REQUIRED COMPONENTS Gui Network Qml Quick QuickControls2)
qt_standard_project_setup(REQUIRES 6.5)

qt_add_executable(inkypaint WIN32
    main.cpp launchersettings.cpp launchersettings.h game.cpp game.h inifile.cpp inifile.h gamesettings.cpp gamesettings.h preparer.cpp preparer.h
    ed25519.cpp ed25519.h linksol.cpp linksol.h linksolpatches.cpp linksolpatches.h onlinemodel.cpp onlinemodel.h keynames.cpp keynames.h modfiles.cpp modfiles.h modsmodel.cpp modsmodel.h
    appmodel.cpp appmodel.h discordipc.h discordpresence.cpp discordpresence.h presencescene.cpp presencescene.h
    presencemodel.cpp presencemodel.h updater.cpp updater.h translator.cpp translator.h)
add_library(inkypaint-shortcuts STATIC ../launcher/Shortcuts/shortcuts.cpp)
target_include_directories(inkypaint-shortcuts PUBLIC ../launcher/Shortcuts/include)
target_sources(inkypaint PRIVATE shortcutsmodel.cpp shortcutsmodel.h)
target_link_libraries(inkypaint PRIVATE inkypaint-shortcuts)
include(controller.cmake)
if(WIN32)
    target_link_libraries(inkypaint-shortcuts PUBLIC ole32 uuid)
endif()
# Discord's rich presence: the application's ID from discord.com/developers (empty, the feature does nothing). The
# environment's INKYPAINT_DISCORD_APP_ID overrides it at run time
set(INKYPAINT_DISCORD_APP_ID "1566012059571982356" CACHE STRING "Discord application ID for the launcher's rich presence (empty: off)")
# The application Discord shows while Splatoon Raiders is the game ("Splatoon Raiders with Inkypaint"). Empty: the launcher
# keeps the first application for both games. The environment's INKYPAINT_DISCORD_APP_ID_RAIDERS overrides it
set(INKYPAINT_DISCORD_APP_ID_RAIDERS "1568601372507508756" CACHE STRING "Discord application ID of the Raiders rich presence (empty: the first one)")
# inkypaint's version, shown in the launcher and on the presence's large image, and compared with the newest release
# for the update banner. A plain variable, not a cache entry: a cache entry keeps the value of the first configure, so
# a bump here never reached a build folder made before it. The unset drops such an old entry
unset(INKYPAINT_VERSION CACHE)
set(INKYPAINT_VERSION "0.3.3")
target_compile_definitions(inkypaint PRIVATE INKYPAINT_DISCORD_APP_ID="${INKYPAINT_DISCORD_APP_ID}"
    INKYPAINT_DISCORD_APP_ID_RAIDERS="${INKYPAINT_DISCORD_APP_ID_RAIDERS}" INKYPAINT_VERSION="${INKYPAINT_VERSION}")
set_source_files_properties(qml/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
# Keep components in the module's resource root. Their implicit directory import must see
# the module qmldir (especially the Theme singleton), including on Qt 6.5–6.7.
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
        qml/Main.qml qml/GameChooser.qml qml/Theme.qml qml/PageScroll.qml qml/Hero.qml qml/PlayPage.qml qml/FilesPage.qml
        qml/SettingsPage.qml qml/OnlinePage.qml qml/SplatMark.qml qml/GlassCard.qml qml/InkButton.qml
        qml/InkText.qml qml/InkSwitch.qml qml/InkField.qml qml/InkChoice.qml qml/InkSlider.qml qml/StepBadge.qml qml/Banner.qml
        qml/Avatar.qml qml/InkBackdrop.qml qml/FileRow.qml qml/PlayerRow.qml qml/SignInCard.qml qml/ModsPage.qml qml/KeyCapture.qml qml/ControllerMap.qml)
# the splats (white masks, tinted where they are drawn) and the icon, from dist/launcher
set(dist "${CMAKE_CURRENT_SOURCE_DIR}/../../dist/launcher")
set_source_files_properties("${dist}/AppIcon-1024.png" PROPERTIES QT_RESOURCE_ALIAS AppIcon.png)
qt_add_resources(inkypaint assets PREFIX /inkypaint/assets BASE "${dist}"
    FILES "${dist}/splat-burst.png" "${dist}/splat-drip.png" "${dist}/splat-streak.png" "${dist}/AppIcon-1024.png")
# the launcher's translations (dist/launcher/i18n/<code>.json, tools/launcher_i18n.py) at :/inkypaint/i18n. There can
# be none: English is the source text and needs no catalog
file(GLOB launcher_catalogs CONFIGURE_DEPENDS "${dist}/i18n/*.json")
if(launcher_catalogs)
    qt_add_resources(inkypaint i18n PREFIX /inkypaint/i18n BASE "${dist}/i18n" FILES ${launcher_catalogs})
endif()
target_link_libraries(inkypaint PRIVATE Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2)

if(WIN32)
    target_sources(inkypaint PRIVATE inkypaint.rc)
    target_link_libraries(inkypaint PRIVATE crypt32) # DPAPI, the LinkSol password
    target_compile_definitions(inkypaint PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
install(TARGETS inkypaint RUNTIME DESTINATION .)
include(runtime.cmake)

include(CTest)
if(BUILD_TESTING)
    add_executable(inkypaint-test-shortcuts EXCLUDE_FROM_ALL ../../tests/launcher_shortcuts.cpp)
    target_include_directories(inkypaint-test-shortcuts PRIVATE ../launcher/Shortcuts/include)
    if(WIN32)
        target_link_libraries(inkypaint-test-shortcuts PRIVATE ole32 uuid)
    endif()
    add_test(NAME launcher_shortcuts COMMAND inkypaint-test-shortcuts)
    add_executable(inkypaint-test-controller EXCLUDE_FROM_ALL ../../tests/launcher_controller.cpp controllerinput.cpp)
    target_include_directories(inkypaint-test-controller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-controller PRIVATE Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2 SDL3::SDL3)
    add_test(NAME launcher_controller COMMAND inkypaint-test-controller)
    set_tests_properties(launcher_controller PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software")
endif()
if(BUILD_TESTING)
    add_executable(inkypaint-test-state EXCLUDE_FROM_ALL
        ../../tests/launcher_qt_state.cpp launchersettings.cpp game.cpp)
    target_include_directories(inkypaint-test-state PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-state PRIVATE Qt6::Gui)
    add_test(NAME launcher_state_relaunch COMMAND inkypaint-test-state)
endif()
if(BUILD_TESTING)
    add_executable(inkypaint-test-dialogs EXCLUDE_FROM_ALL ../../tests/launcher_qt_dialogs.cpp)
    target_link_libraries(inkypaint-test-dialogs PRIVATE Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2)
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-graphics EXCLUDE_FROM_ALL
        ../../tests/launcher_graphics.cpp gamesettings.cpp gamesettings.h inifile.cpp keynames.cpp)
    target_include_directories(inkypaint-test-graphics PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-graphics PRIVATE Qt6::Gui Qt6::Network)
    add_test(NAME launcher_graphics_presets COMMAND inkypaint-test-graphics)
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-switch EXCLUDE_FROM_ALL ../../tests/launcher_switch.cpp)
    target_compile_definitions(inkypaint-test-switch PRIVATE INKY_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    target_link_libraries(inkypaint-test-switch PRIVATE Qt6::Gui Qt6::Qml Qt6::Quick Qt6::QuickControls2)
    add_test(NAME launcher_switch_hit_area COMMAND inkypaint-test-switch)
    set_tests_properties(launcher_switch_hit_area PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-input-pages EXCLUDE_FROM_ALL
        ../../tests/launcher_input_pages.cpp gamesettings.cpp gamesettings.h inifile.cpp keynames.cpp)
    target_include_directories(inkypaint-test-input-pages PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_definitions(inkypaint-test-input-pages PRIVATE INKY_QML_DIR="${CMAKE_CURRENT_SOURCE_DIR}/qml")
    target_link_libraries(inkypaint-test-input-pages PRIVATE Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2)
    add_test(NAME launcher_input_pages COMMAND inkypaint-test-input-pages)
    set_tests_properties(launcher_input_pages PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-mod-paths EXCLUDE_FROM_ALL ../../tests/launcher_mod_paths.cpp modfiles.cpp)
    target_include_directories(inkypaint-test-mod-paths PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-mod-paths PRIVATE Qt6::Core)
    add_test(NAME launcher_mod_paths COMMAND inkypaint-test-mod-paths)
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-presence EXCLUDE_FROM_ALL ../../tests/launcher_presence.cpp presencescene.cpp)
    target_include_directories(inkypaint-test-presence PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-presence PRIVATE Qt6::Core)
    add_test(NAME launcher_presence COMMAND inkypaint-test-presence)
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-runtime EXCLUDE_FROM_ALL ../../tests/launcher_runtime.cpp game.cpp)
    target_include_directories(inkypaint-test-runtime PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-runtime PRIVATE Qt6::Gui)
    add_test(NAME launcher_runtime_discovery COMMAND inkypaint-test-runtime)
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-games EXCLUDE_FROM_ALL ../../tests/launcher_games.cpp
        appmodel.cpp appmodel.h game.cpp gamesettings.cpp gamesettings.h inifile.cpp keynames.cpp
        preparer.cpp preparer.h linksol.cpp linksol.h linksolpatches.cpp linksolpatches.h
        onlinemodel.cpp onlinemodel.h modsmodel.cpp modsmodel.h modfiles.cpp)
    target_include_directories(inkypaint-test-games PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-games PRIVATE Qt6::Gui Qt6::Network)
    if(WIN32)
        target_link_libraries(inkypaint-test-games PRIVATE crypt32)
    endif()
    add_test(NAME launcher_games COMMAND inkypaint-test-games)
    set_tests_properties(launcher_games PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    add_executable(inkypaint-test-direct EXCLUDE_FROM_ALL ../../tests/launcher_direct.cpp
        appmodel.cpp appmodel.h game.cpp gamesettings.cpp gamesettings.h inifile.cpp keynames.cpp
        preparer.cpp preparer.h linksol.cpp linksol.h linksolpatches.cpp linksolpatches.h
        onlinemodel.cpp onlinemodel.h modsmodel.cpp modsmodel.h modfiles.cpp)
    target_include_directories(inkypaint-test-direct PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-direct PRIVATE Qt6::Gui Qt6::Network)
    if(WIN32)
        target_link_libraries(inkypaint-test-direct PRIVATE crypt32)
    endif()
    add_test(NAME launcher_direct COMMAND inkypaint-test-direct)
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-updater EXCLUDE_FROM_ALL ../../tests/launcher_updater.cpp updater.cpp updater.h)
    target_include_directories(inkypaint-test-updater PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(inkypaint-test-updater PRIVATE Qt6::Gui Qt6::Network)
    add_test(NAME launcher_updater COMMAND inkypaint-test-updater)
    set_tests_properties(launcher_updater PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(BUILD_TESTING)
    add_executable(inkypaint-test-codegen-revision EXCLUDE_FROM_ALL ../../tests/launcher_codegen_revision.cpp)
    add_test(NAME launcher_codegen_revision COMMAND inkypaint-test-codegen-revision)
endif()

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
// The inkypaint launcher for Windows and Linux: Qt 6 Quick, the same panes as the Mac's SwiftUI one
// (src/launcher). It sets the game up from the player's own files with the bundled runtime, edits its settings, signs
// in to LinkSol and starts the game
#include "appmodel.h"
#include "launchersettings.h"
#include "presencemodel.h"
#include "updater.h"
#include "shortcutsmodel.h"
#include "translator.h"
#include "controllerinput.h"
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QCommandLineParser>
#include <cstring>

static int directMain(int argc, char** argv) {
    // No QGuiApplication, QML engine or platform plugin: a shortcut needs no display server.
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addOption({"launch-game", "Run a prepared game without a launcher window", "title ID"});
    parser.addOption({"data-dir", "Game data root", "folder"});
    parser.addHelpOption();
    if (!parser.parse(app.arguments()) || !parser.positionalArguments().isEmpty()) {
        qCritical().noquote() << parser.errorText(); return 2;
    }
    migrateLauncherSettings();
    AppModel model;
    if (!model.configureDirectLaunch(parser.value("launch-game"), parser.value("data-dir"))) {
        qCritical("Unknown game title ID."); return 2;
    }
    if (!model.prepared()) { qCritical("Game is not prepared. Open Inkypaint to set it up."); return 1; }
    PresenceModel presence(&model);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &presence, [&presence] { presence.shutdown(); });
    QObject::connect(&model, &AppModel::directLaunchFinished, &app, &QCoreApplication::exit);
    QTimer::singleShot(0, &model, [&] {
        model.play();
        if (!model.playing()) { qCritical().noquote() << model.lastExit(); app.exit(1); }
    });
    return app.exec();
}

int main(int argc, char** argv) {
    initializeLauncherIdentity();
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--launch-game") == 0 || std::strncmp(argv[i], "--launch-game=", 14) == 0)
            return directMain(argc, argv);
    QGuiApplication::setApplicationDisplayName("inkypaint");
    QGuiApplication::setDesktopFileName("inkypaint"); // Wayland matches the window to inkypaint.desktop by it
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    // The system's file chooser for every FileDialog and FolderDialog, through the XDG desktop portal (the platform
    // theme the package ships). Qt picks a theme from the desktop or QT_QPA_PLATFORMTHEME, and most (qt6ct, none on a
    // tiling compositor) have no native dialogs: Qt then draws its own. With no portal running, the portal theme
    // falls back to that same one. Windows and macOS use their own dialogs already. The variable is read once, here,
    // then put back, so what the launcher starts (the game, a file manager) keeps the player's theme
    const QByteArray playerTheme = qgetenv("QT_QPA_PLATFORMTHEME");
    const bool hadTheme = qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME");
    qputenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal");
#endif
    QGuiApplication app(argc, argv);
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    if (hadTheme) qputenv("QT_QPA_PLATFORMTHEME", playerTheme);
    else qunsetenv("QT_QPA_PLATFORMTHEME");
#endif
    app.setWindowIcon(QIcon(":/inkypaint/assets/AppIcon.png"));
    QQuickStyle::setStyle("Basic"); // drawn by the app's own components, the same on every system
    migrateLauncherSettings();
    AppModel model;
    // the launcher's language, before anything below makes its text
    LauncherTranslator translator;
    translator.loadCatalog(model.language());
    QCoreApplication::installTranslator(&translator);
    PresenceModel presence(&model); // Discord's rich presence: inert without an application ID
    ShortcutsModel shortcuts(&model);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &presence, [&presence] { presence.shutdown(); });
    Updater updater(AppModel::version()); // the Forgejo release check, a moment after the start
    QTimer::singleShot(1500, &updater, [&updater] { updater.check(); });
    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("app", &model);
    engine.rootContext()->setContextProperty("updater", &updater);
    engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
    // a live switch: the other catalog, then every qsTr binding again
    QObject::connect(&model, &AppModel::languageChanged, &engine, [&] {
        translator.loadCatalog(model.language());
        engine.retranslate();
    });

    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
                     Qt::QueuedConnection);
    engine.loadFromModule("Inkypaint", "Main");
    if (engine.rootObjects().isEmpty()) return 1;
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    ControllerInput controller(window);
    QObject::connect(&model, &AppModel::minimizeRequested, window, [window, &model] {
        if (model.gamingMode()) window->hide(); else window->showMinimized();
    });
    QObject::connect(&model, &AppModel::restoreRequested, window, [window, &model] {
        if (model.gamingMode()) window->showFullScreen(); else window->showNormal();
        window->raise();
        window->requestActivate();
    });
    // for working on the UI: INKYPAINT_PANE opens a pane, INKYPAINT_ASK=recompile asks the recompile's question,
    // INKYPAINT_SCREENSHOT=file.png saves the window once it has
    // settled and quits
    if (!qEnvironmentVariable("INKYPAINT_PANE").isEmpty()) model.setPane(qEnvironmentVariable("INKYPAINT_PANE"));
    if (qEnvironmentVariable("INKYPAINT_ASK") == "recompile") model.askRecompile(); // the question, for its screenshot
    QString shot = qEnvironmentVariable("INKYPAINT_SCREENSHOT");
    if (!shot.isEmpty())
        QTimer::singleShot(2500, window, [window, shot] {
            window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    return app.exec();
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "appmodel.h"
#include "launchersettings.h"
#include "presencemodel.h"
#include "shortcutsmodel.h"
#include "updater.h"
#include <QCommandLineParser>
#include <QGuiApplication>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <cstring>

static int directMain(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser parser;
    parser.addOption({"launch-game", "Run a prepared game without a launcher window", "title ID"});
    parser.addOption({"data-dir", "Game data root", "folder"});
    parser.addHelpOption();
    if (!parser.parse(app.arguments()) || !parser.positionalArguments().isEmpty()) {
        qCritical().noquote() << parser.errorText();
        return 2;
    }
    migrateLauncherSettings();
    AppModel model;
    if (!model.configureDirectLaunch(parser.value("launch-game"), parser.value("data-dir"))) {
        qCritical("Unknown game title ID.");
        return 2;
    }
    if (!model.prepared()) {
        qCritical("Game is not prepared. Open Inkypaint to set it up.");
        return 1;
    }
    PresenceModel presence(&model);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &presence, [&presence] { presence.shutdown(); });
    QObject::connect(&model, &AppModel::directLaunchFinished, &app, &QCoreApplication::exit);
    QTimer::singleShot(0, &model, [&] {
        model.play();
        if (!model.playing() && !model.launching()) {
            qCritical().noquote() << model.lastExit();
            app.exit(1);
        }
    });
    return app.exec();
}

int main(int argc, char** argv) {
    initializeLauncherIdentity();
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--launch-game") == 0 || std::strncmp(argv[i], "--launch-game=", 14) == 0)
            return directMain(argc, argv);

    QGuiApplication::setApplicationDisplayName("inkypaint");
    QGuiApplication app(argc, argv);
    app.setWindowIcon(QIcon(":/inkypaint/assets/AppIcon.png"));
    QQuickStyle::setStyle("Basic");
    migrateLauncherSettings();

    AppModel model;
    PresenceModel presence(&model);
    ShortcutsModel shortcuts(&model);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &presence, [&presence] { presence.shutdown(); });

    Updater updater(AppModel::version());
    QTimer::singleShot(1500, &updater, [&updater] { updater.check(); });

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty("app", &model);
    engine.rootContext()->setContextProperty("updater", &updater);
    engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
                     Qt::QueuedConnection);
    engine.loadFromModule("Inkypaint", "Main");
    if (engine.rootObjects().isEmpty()) return 1;

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    QObject::connect(&model, &AppModel::minimizeRequested, window, [window, &model] {
        if (model.gamingMode()) window->hide();
        else window->showMinimized();
    });
    QObject::connect(&model, &AppModel::restoreRequested, window, [window, &model] {
        if (model.gamingMode()) window->showFullScreen();
        else window->showNormal();
        window->raise();
        window->requestActivate();
    });

    if (!qEnvironmentVariable("INKYPAINT_PANE").isEmpty()) model.setPane(qEnvironmentVariable("INKYPAINT_PANE"));
    const QString shot = qEnvironmentVariable("INKYPAINT_SCREENSHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(2500, window, [window, shot] {
            window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }
    return app.exec();
}

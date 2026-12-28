// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "appmodel.h"
#include "controllerinput.h"
#include "stickcalibration.h"
#include "inkpaint.h"
#include "launchersettings.h"
#include "overlay_shm.h"
#include "overlayhost.h"
#include "overlaymodel.h"
#include "presencemodel.h"
#include "shortcutsmodel.h"
#include "translator.h"
#include "tray.h"
#include "updater.h"
#include <QCommandLineParser>
#include <QDir>
#include <QFontDatabase>
#include <QApplication>
#include <QProcessEnvironment>
#include <qpa/qwindowsysteminterface.h>
#include <QIcon>
#include <QLibraryInfo>
#include <QLocale>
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
    // QApplication rather than QGuiApplication: the tray's icon and menu are widgets.
    QApplication app(argc, argv);
    app.setWindowIcon(QIcon(":/inkypaint/assets/AppIcon.png"));
    QQuickStyle::setStyle("Basic");

    // From a game library (scripts/launcher_cli.py): its folder, the mods that may run code, and whether to go
    // straight into the game with no window.
    QCommandLineParser parser;
    parser.addOption({"library", "The folder a game library keeps the game in", "folder"});
    // Not "plugin": Qt takes that option for itself.
    parser.addOption({"allow-mod", "A mod in the library's folder that may run code (repeatable)", "mod"});
    parser.addOption({"play", "With --library: start the game, without a window"});
    parser.addOption({"gaming-mode", "Fill the screen"});
    parser.parse(app.arguments());
    if (parser.isSet("library")) {
        Library::use(parser.value("library"), parser.values("allow-mod"));
        keepLauncherSettingsIn(Library::folder() + "/launcher");
    } else {
        migrateLauncherSettings();
    }
    const bool playNow = Library::active() && parser.isSet("play");

    // A second start shows the launcher that is already running (often hidden
    // in the tray) instead of opening another copy.
    std::function<void()> activate = [] {};
    std::function<void(QObject*, std::function<void()>)> playFor = [](QObject*, std::function<void()> ended) { ended(); };
    if (!LauncherTray::claimSingleInstance(&app, playNow, [&activate] { activate(); },
                                           [&playFor](QObject* until, std::function<void()> ended) { playFor(until, ended); }))
        return 0;

    AppModel model;
    LauncherTranslator translator;
    QTranslator qtBase, qtQuick;
    auto loadLanguage = [&] {
        const QLocale locale(model.language());
        QLocale::setDefault(locale);
        for (QTranslator* installed : {static_cast<QTranslator*>(&translator), &qtBase, &qtQuick})
            QCoreApplication::removeTranslator(installed);
        if (model.language() != "en") {
            const auto loadQt = [&](QTranslator& qt, const QString& prefix) {
                if (qt.load(locale, prefix, "_", QLibraryInfo::path(QLibraryInfo::TranslationsPath)) ||
                    qt.load(locale, prefix, "_", QDir(QCoreApplication::applicationDirPath()).filePath("../translations")))
                    QCoreApplication::installTranslator(&qt);
            };
            loadQt(qtBase, "qtbase");
            loadQt(qtQuick, "qtdeclarative");
        }
        if (translator.loadCatalog(model.language()) && !translator.isEmpty())
            QCoreApplication::installTranslator(&translator);
        model.notifyLanguageChanged();
    };
    loadLanguage();
    PresenceModel presence(&model);
    ShortcutsModel shortcuts(&model);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &presence, [&presence] { presence.shutdown(); });
    LauncherTray tray(&model);
    tray.setQuiet(playNow);

    Updater updater(AppModel::version());
    if (!Library::active()) // a library updates its own copy
        QTimer::singleShot(1500, &updater, [&updater] { updater.check(); });

    QQmlApplicationEngine engine;
    registerInkPaint(&engine);
    QString displayFont;
    const auto fontPath = QCoreApplication::applicationDirPath() + QStringLiteral("/project-paintball.ttf");
    if (const int fontId = QFontDatabase::addApplicationFont(fontPath); fontId >= 0)
        displayFont = QFontDatabase::applicationFontFamilies(fontId).value(0);
    engine.rootContext()->setContextProperty("paintballFamily", displayFont);
    engine.rootContext()->setContextProperty("app", &model);
    engine.rootContext()->setContextProperty("updater", &updater);
    engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
    engine.rootContext()->setContextProperty("tray", &tray);
    // The in-game overlay: rendered here, drawn by the game (overlayhost.h).
    OverlayModel overlay(model.online());
    engine.rootContext()->setContextProperty("overlay", &overlay);
    // Joystick calibration: collects each pad's stick boundary and stores it beside the
    // settings file, where the runtime's input poll applies it. The pad owner is created
    // after the window exists, so it is attached further down.
    StickCalibration stickCalibration;
    engine.rootContext()->setContextProperty("stickCalibration", &stickCalibration);
    OverlayHost overlayHost(&engine, &overlay);
    model.setGameEnvironmentHook([&overlayHost](QProcessEnvironment& env) {
        const QString path = overlayHost.start();
        if (!path.isEmpty()) env.insert(QString::fromLatin1(inky_overlay::kEnvPath), path);
    });
    QObject::connect(&model, &AppModel::gameEnded, &overlayHost, [&overlayHost] { overlayHost.stop(); });
    QObject::connect(&model, &AppModel::languageChanged, &engine, [&] {
        loadLanguage();
        shortcuts.refreshAccounts();
        updater.notifyLanguageChanged();
        engine.setUiLanguage(model.language());
        engine.retranslate();
    });
    engine.setUiLanguage(model.language());
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app, [] { QCoreApplication::exit(1); },
                     Qt::QueuedConnection);
    engine.loadFromModule("Inkypaint", "Main");
    if (engine.rootObjects().isEmpty()) return 1;

    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    tray.attach(window);
    // Gamepads drive the launcher window's focus while it is active and shown.
    ControllerInput controller(window);
    stickCalibration.setPads(&controller);
    activate = [&tray] { tray.showWindow(); };
    QObject::connect(&model, &AppModel::minimizeRequested, &tray, &LauncherTray::minimizeWindow);
    QObject::connect(&model, &AppModel::restoreRequested, &tray, &LauncherTray::gameOver);
    playFor = [&model, &tray](QObject* until, std::function<void()> ended) {
        model.play();
        if (model.playing() || model.launching()) {
            QObject::connect(&model, &AppModel::gameEnded, until, ended);
        } else {
            tray.showWindow(); // it says why
            ended();
        }
    };
    if (playNow)
        QTimer::singleShot(0, &model, [&model, &tray] {
            model.play();
            if (!model.playing() && !model.launching()) tray.showWindow(); // it says why
        });

    // Test only: sample data for the damaged-copy popup and the Files page warning, and the game's close request
    if (!qEnvironmentVariable("INKYPAINT_DAMAGED_SAMPLE").isEmpty()) model.useDamagedSample(qEnvironmentVariable("INKYPAINT_DAMAGED_SAMPLE") == QLatin1String("ask"));
    if (!qEnvironmentVariable("INKYPAINT_QUIT_SAMPLE").isEmpty()) QTimer::singleShot(500, &model, [&model] { model.sampleQuitRequest(); });
    if (!qEnvironmentVariable("INKYPAINT_PANE").isEmpty()) model.setPane(qEnvironmentVariable("INKYPAINT_PANE"));
    const QString shot = qEnvironmentVariable("INKYPAINT_SCREENSHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(2500, window, [window, shot] {
            window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }
    // Test only: INKYPAINT_OVERLAY_SELFTEST=<path> creates the overlay's shm
    // file at <path> with sample data and no game, for a fake game to drive
    // (see README, "In-game overlay"). The launcher window stays hidden, as
    // with "Minimize while playing".
    const QString selftest = qEnvironmentVariable("INKYPAINT_OVERLAY_SELFTEST");
    if (!selftest.isEmpty()) {
        overlay.useSampleData();
        if (overlayHost.start(selftest).isEmpty()) return 1;
        window->hide();
        // The offscreen QPA keeps a hidden window as the focus window, which
        // a desktop session doesn't; the overlay's focus needs none.
        QWindowSystemInterface::handleFocusWindowChanged(nullptr);
        QTimer::singleShot(300, &overlay, [&overlay] {
            overlay.showToast(QStringLiteral("Marina"), QObject::tr("Started playing Splatoon 3"), QStringLiteral("00000000000000a1"));
        });
        qInfo().noquote() << "[overlay] self-test shm" << selftest;
    }
    return app.exec();
}

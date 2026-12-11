// SPDX-License-Identifier: GPL-3.0-or-later
#include "appmodel.h"
#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QTimer>
#include <QDebug>
#include <QStandardPaths>

#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return 1; } } while (0)
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (qEnvironmentVariableIsSet("INKY_TEST_DIRECT_CHILD")) {
        if (qEnvironmentVariableIsSet("INKYPAINT_LAUNCHER")) return 91;
        if (qEnvironmentVariableIsSet("INKYPAINT_LINKSOL_STDIN")) return 92;
        QFile input; input.open(stdin, QIODevice::ReadOnly);
        if (!input.readAll().isEmpty()) return 93;
        qInfo("direct launch fixture ran");
        return 37;
    }
    QTemporaryDir temp;
    CHECK(temp.isValid());
    QCoreApplication::setOrganizationName("InkypaintTests");
    QCoreApplication::setApplicationName("DirectLaunch");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
    QSettings().setValue("dataFolder", temp.filePath("remembered"));
    QSettings().setValue("selectedGame", "0100C2500FC20000");
    QSettings().setValue("linksolUser", "inkypaint-test-no-such-account");
    QSettings().setValue("sourceFolder/0400380020056000", temp.filePath("source"));
    GamePaths paths{temp.filePath("a data folder")}; paths.titleID = "0400380020056000";
    CHECK(QDir().mkpath(paths.gameDir()));
    CHECK(QFile::copy(QCoreApplication::applicationFilePath(), paths.executable()));
    QFile(paths.executable()).setPermissions(QFile::permissions(paths.executable()) | QFileDevice::ExeOwner);
    { QFile code(paths.code()); CHECK(code.open(QIODevice::WriteOnly)); } // a prepared game holds its code too
    qputenv("INKYPAINT_RUNTIME", QCoreApplication::applicationFilePath().toUtf8());
    qputenv("INKY_TEST_DIRECT_CHILD", "1");
    qputenv("INKYPAINT_LAUNCHER", "1");
    qputenv("INKYPAINT_LINKSOL_STDIN", "1"); // stale inherited flags must not leak into an offline run
    AppModel model;
    CHECK(!model.configureDirectLaunch("not-a-game", paths.data));
    CHECK(model.configureDirectLaunch(paths.titleID, paths.data));
    CHECK(model.raiders() && model.prepared());
    CHECK(QSettings().value("dataFolder").toString() == temp.filePath("remembered"));
    CHECK(QSettings().value("selectedGame").toString() == "0100C2500FC20000");
    model.settings()->setRaw("linksol", "1", "Network");
    model.play();
    CHECK(!model.playing() && model.lastExit().contains("Sign in"));
    model.settings()->setRaw("linksol", "0", "Network");
    int minimized = 0, restored = 0;
    QObject::connect(&model, &AppModel::minimizeRequested, [&] { ++minimized; });
    QObject::connect(&model, &AppModel::restoreRequested, [&] { ++restored; });
    QObject::connect(&model, &AppModel::directLaunchFinished, &app, &QCoreApplication::exit);
    QTimer::singleShot(10000, &app, [&] { app.exit(90); });
    QTimer::singleShot(0, &model, &AppModel::play);
    CHECK(app.exec() == 37);
    CHECK(!model.playing() && minimized == 0 && restored == 0);
    qInfo("Direct launch selection, credentials gate, stdin, environment and lifecycle passed");
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "appmodel.h"
#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QDebug>
#include <QEventLoop>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonArray>
#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return 1; } } while (0)
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().contains("-x")) {
        const auto args = app.arguments();
        QFile log(qEnvironmentVariable("INKY_TEST_EXTRACTOR_LOG"));
        CHECK(log.open(QIODevice::WriteOnly));
        log.write(QJsonDocument(QJsonArray::fromStringList(args)).toJson()); log.close();
        int out = args.indexOf("--out"); CHECK(out >= 0 && out + 1 < args.size());
        CHECK(QDir().mkpath(args[out + 1] + "/exefs") && QDir().mkpath(args[out + 1] + "/romfs"));
        QFile main(args[out + 1] + "/exefs/main"); CHECK(main.open(QIODevice::WriteOnly)); main.write("fixture");
        return 0;
    }
    // A synthetic compiler subprocess: record the launcher's real arguments and make its completion marker.
    if (app.arguments().contains("-r")) {
        const QStringList args = app.arguments();
        QFile log(qEnvironmentVariable("INKY_TEST_COMPILER_LOG"));
        CHECK(log.open(QIODevice::WriteOnly));
        log.write(QJsonDocument(QJsonArray::fromStringList(args)).toJson());
        log.close();
        int dataIndex = args.indexOf("--data");
        CHECK(dataIndex >= 0 && dataIndex + 1 < args.size());
        GamePaths fixture{args[dataIndex + 1]}; fixture.titleID = "0400380020056000";
        CHECK(QDir().mkpath(fixture.gameDir()));
        CHECK(QFile::exists(fixture.executable()) || QFile::copy(QCoreApplication::applicationFilePath(), fixture.executable()));
        { QFile code(fixture.code()); CHECK(code.open(QIODevice::WriteOnly)); } // the recompile's code, made last
        return 0;
    }
    QCoreApplication::setOrganizationName("InkypaintTests");
    QCoreApplication::setApplicationName("RaidersSelection");
    QTemporaryDir temp;
    CHECK(temp.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temp.path());
    const QString data = temp.filePath("data"), input = temp.filePath("decrypted");
    QSettings().setValue("dataFolder", data);
    AppModel model;
    CHECK(model.gameIndex() == 0);
    // nothing is set up: two entries, none installed
    CHECK(model.games().size() == 2 && model.installedCount() == 0);
    CHECK(model.games().at(0).toMap().value("selected").toBool() && !model.games().at(1).toMap().value("selected").toBool());
    model.settings()->setRaw("fullscreen", "1", "Display");
    model.setGameIndex(1);
    CHECK(model.gameName() == "Splatoon Raiders");
    CHECK(model.games().at(1).toMap().value("selected").toBool());
    {   // a recompiled game is installed and counted
        GamePaths one{data}; one.titleID = "0400380020056000";
        CHECK(QDir().mkpath(one.gameDir()));
        QFile exe(one.executable());
        CHECK(exe.open(QIODevice::WriteOnly)); exe.write("x"); exe.close();
        exe.setPermissions(exe.permissions() | QFileDevice::ExeOwner);
        CHECK(model.installedCount() == 0); // the runtime's copy alone: a recompile that stopped deleted the code
        { QFile code(one.code()); CHECK(code.open(QIODevice::WriteOnly)); }
        CHECK(model.installedCount() == 1 && model.games().at(1).toMap().value("installed").toBool());
        CHECK(QFile::remove(one.executable()));
        CHECK(model.installedCount() == 0);
    }
    CHECK(!model.useDecryptedFolder(temp.path()));
    CHECK(QDir().mkpath(input + "/exefs") && QDir().mkpath(input + "/romfs"));
    QFile main(input + "/exefs/main");
    CHECK(main.open(QIODevice::WriteOnly)); main.write("fixture"); main.close();
    CHECK(model.useDecryptedFolder(QUrl::fromLocalFile(input).toString()));
    CHECK(model.extracted());
    // NUP selection is separate from loose folders and survives game switching.
    QFile nup(temp.filePath("Raiders.NUP"));
    CHECK(nup.open(QIODevice::WriteOnly)); nup.write("NUP\1", 4); nup.close();
    CHECK(model.useNupFile(QUrl::fromLocalFile(nup.fileName()).toString()));
    CHECK(model.sourceFolder().isEmpty() && model.sourcePackage() == nup.fileName());
    CHECK(!model.extracted());
    CHECK(QSettings().value("sourcePackage/0400380020056000").toString() == nup.fileName());
    GamePaths packagePaths{data}; packagePaths.titleID = "0400380020056000"; packagePaths.sourcePackage = nup.fileName();
    const QString oldWork = packagePaths.work();
    CHECK(oldWork.contains("raiders-nup/"));
    CHECK(nup.open(QIODevice::Append)); nup.write("changed header"); nup.close();
    CHECK(packagePaths.work() != oldWork);
    model.setGameIndex(0);
    CHECK(!model.useNupFile(nup.fileName()));
    model.setGameIndex(1);
    CHECK(model.sourcePackage() == nup.fileName());
    CHECK(!model.useNupFile(temp.filePath("missing.nup")));
    CHECK(model.useDecryptedFolder(input));
    CHECK(model.sourcePackage().isEmpty() && model.extracted());
    model.settings()->setRaw("fullscreen", "0", "Display");
    GamePaths raiders{data}; raiders.titleID = "0400380020056000";
    QFile raidersIni(raiders.settings()); CHECK(raidersIni.open(QIODevice::ReadOnly));
    CHECK(raidersIni.readAll().contains("fullscreen=0"));
    model.setGameIndex(0);
    CHECK(model.gameName() == "Splatoon 3");
    GamePaths splatoon{data};
    QFile splatoonIni(splatoon.settings()); CHECK(splatoonIni.open(QIODevice::ReadOnly));
    CHECK(splatoonIni.readAll().contains("fullscreen=1"));
    // Import a catalog without inheriting its upstream defaults, then exercise the ExeFS stamp path.
    QFile catalog(temp.filePath("fixture.pchtxt"));
    CHECK(catalog.open(QIODevice::WriteOnly));
    catalog.write("@nsobid-28C4287AEE36F7499DA60F3E68B54C70DA382D75\n"
                  "@flag offset_shift 0x100\n// First\n@enabled\n100 AABB\n"
                  "// Second\n@disabled\n200 \"text\"\n");
    catalog.close();
    CHECK(QDir().mkpath(splatoon.gameDir()));
    QFile splatoonExe(splatoon.executable());
    CHECK(splatoonExe.open(QIODevice::WriteOnly));
    splatoonExe.close();
    CHECK(splatoonExe.setPermissions(splatoonExe.permissions() | QFileDevice::ExeOwner));
    { QFile code(splatoon.code()); CHECK(code.open(QIODevice::WriteOnly)); }
    model.mods()->importCoxxPatches(QUrl::fromLocalFile(catalog.fileName()));
    CHECK(model.mods()->coxxPatches().size() == 2 && model.mods()->coxxNeedsPreparation() && !model.mods()->needsRecompile());
    CHECK(!model.mods()->coxxPatches().first().toMap().value("on").toBool());
    model.mods()->setCoxxPatch(1, true);
    CHECK(!model.mods()->needsRecompile() && model.mods()->mods().isEmpty());
    QFile active(QDir(model.mods()->folder()).filePath("../coxxs-launch.pchtxt"));
    CHECK(active.open(QIODevice::ReadOnly));
    const auto selected = active.readAll();
    active.close();
    CHECK(selected.contains("// First\n@disabled") && selected.contains("// Second\n@enabled\n200 \"text\""));
    QFile stamp(QDir(splatoon.gameDir()).filePath(splatoon.titleID + ".abi"));
    CHECK(stamp.open(QIODevice::WriteOnly));
    stamp.write("1\nmade opt=2 aot=1 found=0 code=0\ncoxxs-launch 1\n");
    stamp.close();
    model.mods()->refresh();
    CHECK(!model.mods()->needsRecompile());
    model.mods()->setCoxxPatch(1, false);
    CHECK(!active.exists() && !model.mods()->needsRecompile() && !model.mods()->coxxNeedsPreparation());
    CHECK(!model.useDecryptedFolder(input));
    model.setGameIndex(1);
    CHECK(model.extracted());
    AppModel relaunched;
    CHECK(relaunched.gameIndex() == 1 && relaunched.extracted());
    CHECK(relaunched.gameName() == "Splatoon Raiders");
    const QString compilerLog = temp.filePath("compiler-args.json");
    qputenv("INKYPAINT_RUNTIME", QCoreApplication::applicationFilePath().toUtf8());
    qputenv("INKY_TEST_COMPILER_LOG", compilerLog.toUtf8());
    // the Files page's optimization slider: 3 unless a level was picked, and the level reaches the recompile as -O
    CHECK(model.recompileOptimization() == 3 && relaunched.recompileOptimization() == 3);
    model.setRecompileOptimization(1);
    CHECK(model.recompileOptimization() == 1 && QSettings().value("recompileOptimization").toInt() == 1);
    CHECK(AppModel().recompileOptimization() == 1);
    model.setRecompileOptimization(9); // out of the slider's range: the last step
    CHECK(model.recompileOptimization() == 3);
    model.setRecompileOptimization(1);
    QEventLoop loop;
    QTimer deadline; deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(model.preparer(), &Preparer::finished, &loop, &QEventLoop::quit);
    model.requestPrepare();
    CHECK(model.setupStep() == "idle"); // decrypted Raiders must not ask for S3 keys or patches
    if (model.preparer()->running()) { deadline.start(10000); loop.exec(); }
    CHECK(model.preparer()->phase() == "done");
    QFile logged(compilerLog); CHECK(logged.open(QIODevice::ReadOnly));
    const QJsonArray args = QJsonDocument::fromJson(logged.readAll()).array();
    CHECK(args.contains("-r") && args.contains(input));
    CHECK(args.contains("--runtime") && args.contains(QCoreApplication::applicationFilePath()));
    CHECK(args.contains("--outdir") && args.contains(raiders.recompiled()));
    CHECK(!args.contains("--keys") && !args.contains("--update") && !args.contains("-x"));
    const int level = args.indexOf("-O");
    CHECK(level >= 0 && level + 1 < args.size() && args.at(level + 1) == "1");
    CHECK(model.prepared());
    logged.close();
    const QString installed = QDir(raiders.gameDir()).filePath(raiders.titleID + "_data");
    CHECK(QDir().mkpath(installed + "/exefs") && QDir().mkpath(installed + "/romfs"));
    QFile cachedMain(installed + "/exefs/main");
    CHECK(cachedMain.open(QIODevice::WriteOnly));
    cachedMain.close();
    // a Recompile button asks first: nothing runs until the answer is yes, and Cancel leaves the game as it is
    CHECK(model.recompileAsk().isEmpty());
    model.askRecompile();
    CHECK(model.recompileAsk() == "code" && !model.preparer()->running());
    model.answerRecompile(false);
    CHECK(model.recompileAsk().isEmpty() && !model.preparer()->running() && model.prepared());
    model.askRecompile(true);
    CHECK(model.recompileAsk() == "full");
    model.answerRecompile(false);
    CHECK(model.recompileAsk().isEmpty() && !model.preparer()->running() && model.setupStep() == "idle");
    // set up with no work/ folder: the extraction its data folder keeps is the one the Recompile button uses
    CHECK(raiders.isExtracted() && raiders.work() == installed);
    model.preparer()->reset();
    model.preparer()->start(nullptr, raiders);
    if (model.preparer()->running()) { deadline.start(10000); loop.exec(); }
    CHECK(model.preparer()->phase() == "done");
    CHECK(logged.open(QIODevice::ReadOnly));
    const auto reused = QJsonDocument::fromJson(logged.readAll()).array();
    CHECK(reused.contains("-r") && reused.contains(installed) && !reused.contains("-x"));
    logged.close();
    CHECK(model.useNupFile(nup.fileName()));
    const QString extractorLog = temp.filePath("extractor-args.json");
    qputenv("INKY_TEST_EXTRACTOR_LOG", extractorLog.toUtf8());
    model.requestPrepare();
    if (model.preparer()->running()) { deadline.start(10000); loop.exec(); }
    CHECK(model.preparer()->phase() == "done" && model.extracted());
    QFile extraction(extractorLog); CHECK(extraction.open(QIODevice::ReadOnly));
    const auto extractedArgs = QJsonDocument::fromJson(extraction.readAll()).array();
    CHECK(extractedArgs.contains("-x") && extractedArgs.contains(nup.fileName()));
    CHECK(!extractedArgs.contains("--keys") && !extractedArgs.contains("--update"));
    CHECK(logged.open(QIODevice::ReadOnly));
    const auto nupCompile = QJsonDocument::fromJson(logged.readAll()).array();
    CHECK(nupCompile.contains("-r") && nupCompile.contains(packagePaths.work()));
#ifdef Q_OS_LINUX
    { // the saves' folders, as the runtime picks them: the user folder's save/ unless a .scarletnx folder holds the game
        qputenv("XDG_DATA_HOME", temp.filePath("xdg").toUtf8());
        GamePaths saves{data}; saves.titleID = "0100C2500FC20000";
        const QString global = temp.filePath("xdg/scarletnx/save"), own = saves.gameDir() + "/0100C2500FC20000_data/save";
        CHECK(saves.saveDirectories("global") == QStringList{global});
        CHECK(saves.saveDirectories("game") == QStringList{own});
        CHECK(QDir().mkpath(own + "/user")); // a folder a mount made, with no save in it
        CHECK(QDir().mkpath(global + "/user.0123/0100C2500FC20000"));
        { QFile file(global + "/user.0123/0100C2500FC20000/save.dat"); CHECK(file.open(QIODevice::WriteOnly)); }
        CHECK(saves.saveDirectories("game") == QStringList{global}); // the other layout's save is the one played
        { QFile file(own + "/user/save.dat"); CHECK(file.open(QIODevice::WriteOnly)); }
        CHECK(saves.saveDirectories("game") == (QStringList{own, global}));
        CHECK(saves.saveDirectories("global") == (QStringList{global, own}));
        GamePaths portable{temp.filePath("portable/.scarletnx/data")}; portable.titleID = "0100C2500FC20000";
        CHECK(QDir().mkpath(portable.gameDir()));
        CHECK(portable.sharedSaveDirectory() == temp.filePath("portable/.scarletnx/save"));
        qunsetenv("XDG_DATA_HOME");
    }
#endif
    return 0;
}

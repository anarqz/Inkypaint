// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "game.h"
#include "ed25519.h"
#include "gamesettings.h"
#include "grid0.h"
#include "grid0patches.h"
#include "modfiles.h"
#include "overlay_shm.h"
#include "overlayinput.h"
#include "preparer.h"
#include "scarlet_migration.h"
#include "translator.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cassert>
#include <iostream>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    // 1. Verify nxnative GamePaths detection on synthetic prepared work dir.
    QTemporaryDir tmp;
    assert(tmp.isValid());
#ifdef Q_OS_LINUX
    qputenv("XDG_DATA_HOME", tmp.filePath("data").toUtf8());
    QString credentialError, storedServer;
    assert(Grid0Credentials::save("primary-fixture", "first", Grid0::defaultServer, &credentialError));
    assert(Grid0Credentials::save("alternate-fixture", "second", "localhost:8443", &credentialError));
    assert(Grid0Credentials::savedAccount() == "alternate-fixture");
    assert(Grid0Credentials::load("primary-fixture").isNull());
    assert(Grid0Credentials::load("alternate-fixture", &storedServer) == "second");
    assert(storedServer == "localhost:8443");
#endif

    // RFC 8032 section 7.1, test 1.
    const auto publicKey = QByteArray::fromHex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
    auto signature = QByteArray::fromHex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
                                         "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    assert(ed25519Verify({}, signature, publicKey));
    assert(!ed25519Verify("changed manifest", signature, publicKey));
    signature[0] = signature[0] ^ 1;
    assert(!ed25519Verify({}, signature, publicKey));
    const QString work = tmp.filePath("0100C2500FC20000-work");
    QDir().mkpath(work + "/extract/ExeFS");
    QDir().mkpath(work + "/pc/build/aot");
    QDir().mkpath(work + "/pc/linked");
    QDir().mkpath(work + "/pc-spv-light");
    auto touch = [](const QString& p, const QByteArray& data = "x") {
        QFile f(p);
        assert(f.open(QIODevice::WriteOnly));
        f.write(data);
        f.setPermissions(f.permissions() | QFileDevice::ExeOwner | QFileDevice::ExeUser);
    };
    touch(work + "/extract/ExeFS/main");
    touch(work + "/extract/RomFS.img");
#ifdef Q_OS_WIN
    touch(work + "/pc/build/aot/inkypaint-aot-run.exe");
#else
    touch(work + "/pc/build/aot/inkypaint-aot-run");
#endif
    touch(work + "/pc/linked/modules.tsv");
    touch(work + "/pc-spv-light/0000000000000001.spv");

    GamePaths gp;
    gp.data = work;
    assert(gp.isExtracted());
    assert(gp.isPrepared());
    assert(!Grid0Patches::compiledIn(gp));

    touch(work + "/pc/linked/grid0-patches.stamp", "grid0plus-online\n");
    assert(Grid0Patches::compiledIn(gp));

    // 1b. Verify NSO build ID detection & version reporting for 12.0.1 and 11.3.0.
    auto makeNsoHeader = [](const char* hex20) {
        QByteArray hdr(0x60, '\0');
        hdr.replace(0, 4, "NSO0");
        const QByteArray bid = QByteArray::fromHex(hex20);
        assert(bid.size() == 20);
        hdr.replace(0x40, 20, bid);
        return hdr;
    };
    touch(work + "/extract/ExeFS/main", makeNsoHeader("90550D9101B015325E1A1C2D4195ADB462422D52"));
    assert(gp.detectedBuildId() == "90550D9101B015325E1A1C2D4195ADB462422D52");
    assert(gp.version() == "12.0.1");
    assert(!Grid0Patches::installed(gp));
    QDir().mkpath(work + "/grid0-mods/grid0plus-s3certpin_bypass/exefs");
    touch(work + "/grid0-mods/grid0plus-s3certpin_bypass/exefs/90550D9101B015325E1A1C2D4195ADB462422D52.ips", "PATCHEOF");
    assert(Grid0Patches::installed(gp));

    touch(work + "/extract/ExeFS/main", makeNsoHeader("28C4287AEE36F7499DA60F3E68B54C70DA382D75"));
    assert(gp.detectedBuildId() == "28C4287AEE36F7499DA60F3E68B54C70DA382D75");
    assert(gp.version() == "11.3.0");
    assert(!Grid0Patches::installed(gp));
    touch(work + "/grid0-mods/grid0plus-s3certpin_bypass/exefs/28C4287AEE36F7499DA60F3E68B54C70DA382D75.ips", "PATCHEOF");
    assert(Grid0Patches::installed(gp));
    assert(gp.onlineSupported());

    // 1b'. Another build (12.0.0) names the game's own version and is not supported online.
    QByteArray nacp(0x4000, '\0');
    nacp.replace(0x3060, 6, "12.0.0");
    touch(work + "/extract/control.nacp", nacp);
    assert(gp.displayVersion() == "12.0.0");
    touch(work + "/extract/ExeFS/main", makeNsoHeader("6CBB16698653E1AF3C3A7602164819BB3750866B"));
    assert(gp.version() == "12.0.0");
    assert(!gp.onlineSupported());
    touch(work + "/extract/control.nacp", QByteArray(0x100, '\0'));   // no display version: the build ID's start
    assert(gp.version() == "6CBB1669");
    QFile::remove(work + "/extract/control.nacp");
    touch(work + "/extract/ExeFS/main", makeNsoHeader("28C4287AEE36F7499DA60F3E68B54C70DA382D75"));
    assert(gp.version() == "11.3.0");
    assert(gp.onlineSupported());

    // 1c. Verify GameSources::take() prefers newer update NSP (v2883584 > v2752512) regardless of scan order.
    const QString nspDir = tmp.filePath("nsps");
    QDir().mkpath(nspDir);
    const QString baseNsp = nspDir + "/Splatoon 3 [0100C2500FC20000][v0].nsp";
    const QString updOld = nspDir + "/Splatoon 3 11.3.0 [0100C2500FC20800][v2752512][UPD].nsp";
    const QString updNew = nspDir + "/Splatoon 3 [0100C2500FC20800][v2883584][Up v12.0.1].nsp";
    const QString keysFile = nspDir + "/prod.keys";
    touch(baseNsp);
    touch(updOld);
    touch(updNew);
    touch(keysFile);
    GameSources sources;
    sources.take(updNew);
    sources.take(updOld);
    sources.take(baseNsp);
    sources.take(keysFile);
    assert(sources.complete());
    assert(sources.update_ == updNew);
    assert(sources.base_ == baseNsp);

    // 2. Verify JWT -> 3-line nxnative stdin credential builder.
    const qint64 exp = QDateTime::currentSecsSinceEpoch() + 3600;
    const QByteArray hdr = QByteArray("{\"alg\":\"RS256\"}").toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    const QByteArray body = QJsonDocument(QJsonObject{{"sub", "1a2b3c4d5e6f7788"}, {"exp", exp}})
                                .toJson(QJsonDocument::Compact)
                                .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    const QString jwt = QString::fromLatin1(hdr + "." + body + ".signature_123");
    QByteArray stdinPayload;
    QString err;
    assert(grid0BuildGameCredential(jwt, &stdinPayload, &err));
    const QList<QByteArray> lines = stdinPayload.split('\n');
    assert(lines.size() == 4 && lines[0] == "1a2b3c4d5e6f7788" && lines[1] == QByteArray::number(exp) && lines[2] == jwt.toUtf8());

    // 3. Verify GameSettings persistence.
    GameSettings gs;
    gs.setPath(gp.settings());
    gs.set("nickname", "SquidKid");
    gs.set("fps_limit", "60");
    gs.set("fullscreen", "1");
    gs.set("aspect_mode", "dynamic");
    gs.set("perf_overlay", "1");
    assert(gs.value("nickname") == "SquidKid");
    assert(gs.label("fps_limit") == "60 FPS");
    assert(gs.value("fullscreen") == "1");
    assert(gs.label("aspect_mode") == "Dynamic (match window)");
    assert(gs.value("perf_overlay") == "1");

    // 4. Verify graphics presets & LAN/ZeroTier adapters list.
    gs.applyGraphicsPreset("Performance");
    assert(gs.value("shadows") == "0");
    assert(gs.value("bloom") == "0");
    assert(gs.value("lod_scale") == "0.35");
    gs.applyGraphicsPreset("Quality");
    assert(gs.value("shadows") == "1");
    assert(gs.value("depth_of_field") == "1");
    assert(gs.value("anisotropy") == "16");
    const QVariantList adapters = gs.adapters();
    assert(adapters.size() >= 3);
    assert(adapters[0].toMap().value("value").toString().isEmpty());
    assert(adapters[1].toMap().value("value").toString() == "virtual");
    assert(adapters.last().toMap().value("value").toString() == "all");

    // 5. Labels and an existing status follow the same live catalog switch.
    LauncherTranslator tr;
    assert(tr.loadCatalog("en"));
    assert(tr.isEmpty());
    auto queuedStatus = uiMessage("Compiling game modules (%1/%2)", "3", "11");
    assert(queuedStatus.text() == "Compiling game modules (3/11)");
    for (const char* code : {"es-419", "de", "ja"}) {
        assert(tr.loadCatalog(code));
        assert(QCoreApplication::installTranslator(&tr));
        for (const char* label : {"Register on Discord", "Reset colors", "Copy Log", "Compiling game modules (%1/%2)"}) {
            const QString localized = QCoreApplication::translate("Launcher", label);
            assert(!localized.isEmpty() && localized != QString::fromUtf8(label));
        }
        assert(queuedStatus.text().contains("3/11"));
        assert(queuedStatus.text() != "Compiling game modules (3/11)");
        assert(QCoreApplication::removeTranslator(&tr));
    }
    assert(tr.loadCatalog("en"));
    assert(queuedStatus.text() == "Compiling game modules (3/11)");

    // 6. Verify ModFiles discovery, installation, off-list, and ExeFS stamp.
    const QString srcMod = tmp.filePath("download-mod");
    QDir().mkpath(srcMod + "/atmosphere/contents/0100C2500FC20000/romfs/Model");
    QDir().mkpath(srcMod + "/atmosphere/contents/0100C2500FC20000/exefs");
    QDir().mkpath(srcMod + "/flexlion3");
    touch(srcMod + "/atmosphere/contents/0100C2500FC20000/romfs/Model/test.bfres", "mesh");
    touch(srcMod + "/atmosphere/contents/0100C2500FC20000/exefs/demo.pchtxt", "@nsobid-90550D9101B015325E1A1C2D4195ADB462422D52\n@enabled\n00000000 1F2003D5\n");
    touch(srcMod + "/flexlion3/config.txt", "ok");
    const QStringList roots = ModFiles::roots(srcMod);
    assert(roots.size() == 1);
    const QString modTarget = gp.modsDir() + "/" + ModFiles::freeName(gp.modsDir(), QFileInfo(roots[0]).fileName(), "MyCoolMod");
    UiMessage modErr;
    assert(ModFiles::install(roots[0], modTarget, &modErr, srcMod));
    assert(ModFiles::hasRomfs(modTarget));
    assert(ModFiles::hasCode(modTarget));
    assert(ModFiles::hasSdmc(modTarget));
    const QStringList listed = ModFiles::list(gp.modsDir());
    assert(listed.contains("MyCoolMod"));
    const QString stampOn = ModFiles::stamp(gp.modsDir(), "");
    const QString offList = ModFiles::setOff("", "MyCoolMod", true);
    assert(ModFiles::isOff(offList, "MyCoolMod"));
    const QString stampOff = ModFiles::stamp(gp.modsDir(), offList);
    assert(!stampOn.isEmpty() && stampOn != stampOff);
    touch(gp.modsStampFile(), stampOn.toUtf8() + "\n");
    assert(ModFiles::recorded(gp.modsStampFile()) == stampOn);

    // 7. Verify KBM remapper bindings, icon pack discovery, and live .icon-pack requests.
    assert(gs.kbmControls().size() == 25);
    assert(gs.kbmBinding("zr", false) == "Mouse Left");
    assert(gs.kbmBinding("zl", false) == "Left Shift");
    assert(gs.kbmBinding("r", false) == "Mouse Right");
    assert(gs.kbmBinding("l", true) == "Q");
    gs.setKbmBinding("zr", false, "Mouse Left,F");
    assert(gs.kbmBinding("zr", false) == "Mouse Left,F");
    gs.resetKbmBindings(false);
    assert(gs.kbmBinding("zr", false) == "Mouse Left");

    QDir().mkpath(work + "/icon-packs/custom-pack");
    touch(work + "/icon-packs/custom-pack/pack.txt", "buttons pad\n");
    const QVariantList packs = gs.iconPacks();
    QStringList packValues;
    for (const QVariant& item : packs) packValues << item.toMap().value("value").toString();
    assert(packValues.contains("custom-pack"));
    if (!Bundled::iconPacksDir().isEmpty()) {
        assert(packValues.contains("kbm-dark"));
        assert(packValues.contains("ps5"));
        assert(packValues.contains("xbox"));
    }
    gs.set("icon_pack_custom", "custom-pack");
    {
        QFile req(work + "/0100C2500FC20000.icon-pack");
        assert(req.open(QIODevice::ReadOnly));
        assert(QString::fromUtf8(req.readAll()).trimmed() == "custom:custom-pack");
    }
    gs.set("icon_pack_follow", "0");
    {
        QFile req(work + "/0100C2500FC20000.icon-pack");
        assert(req.open(QIODevice::ReadOnly));
        assert(QString::fromUtf8(req.readAll()).trimmed() == "follow:0");
    }

    // 8. Verify DLC NSP detection in GameSources.
    {
        GameSources dlcSrc;
        const QString dlcDir = tmp.filePath("dlc-scan");
        QDir().mkpath(dlcDir);
        touch(dlcDir + "/Splatoon 3 [0100C2500FC20000][v0].nsp", "base");
        touch(dlcDir + "/Splatoon 3 [0100C2500FC20800][v2883584].nsp", "upd");
        touch(dlcDir + "/Splatoon 3 Expansion Pass [0100C2500FC21001][v0].nsp", "dlc1");
        touch(dlcDir + "/Splatoon 3 Side Order [0100C2500FC21002][v0].nsp", "dlc2");
        touch(dlcDir + "/prod.keys", "keys");
        dlcSrc.scan(dlcDir);
        assert(dlcSrc.complete());
        assert(dlcSrc.dlcs_.size() == 2);
        assert(!dlcSrc.dlcSummary().isEmpty());
        dlcSrc.clearDlcs();
        assert(dlcSrc.dlcs_.isEmpty());
    }

    // 9. Verify ScarletNX Inkypaint detection & safe migration (separate destination, never copies executables).
    {
        const QString oldRoot = tmp.filePath("old-scarlet/inkypaint/data");
        const QString oldTitle = oldRoot + "/recompiled/0100C2500FC20000";
        const QString newData = tmp.filePath("new-nxnative-data");
        QDir().mkpath(oldTitle + "/save/user0");
        QDir().mkpath(oldTitle + "/mods/my-gear-mod/romfs/Model");
        QDir().mkpath(oldTitle + "/mods/grid0plus-oldpatch/exefs");
        QDir().mkpath(oldTitle + "/bcat/01");
        touch(oldTitle + "/save/user0/save.dat", "save-bytes");
        touch(oldTitle + "/0100C2500FC20000.ini", "fullscreen = 1\nscarletnx_bin = /old/splatoon3\n");
        touch(oldTitle + "/mods/my-gear-mod/romfs/Model/hat.bfres", "hat");
        touch(oldTitle + "/mods/grid0plus-oldpatch/exefs/old.ips", "ips");
        touch(oldTitle + "/bcat/01/fest.byml", "fest");
        touch(oldTitle + "/splatoon3", "ELF-old-scarlet-binary");
        touch(oldTitle + "/inkypaint.exe", "MZ-old-scarlet-exe");

        const ScarletMigrationCandidate cand = ScarletMigration::detect({oldRoot}, newData);
        assert(cand.valid());
        assert(QDir::cleanPath(cand.targetDataDir) != QDir::cleanPath(cand.sourceRoot));
        assert(cand.summary().contains("Saves"));
        assert(cand.summary().contains("Settings"));
        assert(cand.summary().contains("Mods"));

        QString migErr;
        assert(ScarletMigration::migrate(cand, &migErr));
        GamePaths migrated;
        migrated.data = cand.targetDataDir;
        assert(QFileInfo(migrated.saveDir() + "/save/user0/save.dat").isFile());
        assert(QFileInfo(migrated.modsDir() + "/my-gear-mod/romfs/Model/hat.bfres").isFile());
        assert(!QFileInfo(migrated.modsDir() + "/grid0plus-oldpatch/exefs/old.ips").exists());
        assert(QFileInfo(migrated.bcatDir() + "/01/fest.byml").isFile());
        assert(!QFileInfo(migrated.workDir() + "/splatoon3").exists());
        assert(!QFileInfo(migrated.workDir() + "/inkypaint.exe").exists());
        {
            QFile ini(migrated.settings());
            assert(ini.open(QIODevice::ReadOnly));
            const QString txt = QString::fromUtf8(ini.readAll());
            assert(txt.contains("fullscreen = 1"));
            assert(!txt.contains("scarletnx_bin"));
        }
    }

    // The in-game overlay's pure pieces: GLFW keys from the game, buffer
    // choice in the triple buffer, and the frame size for a view.
    {
        using namespace inky_overlay;
        assert(OverlayInput::qtKey(65) == Qt::Key_A);
        assert(OverlayInput::qtKey(48) == Qt::Key_0);
        assert(OverlayInput::qtKey(32) == Qt::Key_Space);
        assert(OverlayInput::qtKey(256) == Qt::Key_Escape);
        assert(OverlayInput::qtKey(257) == Qt::Key_Return);
        assert(OverlayInput::qtKey(258) == Qt::Key_Tab);
        assert(OverlayInput::qtKey(259) == Qt::Key_Backspace);
        assert(OverlayInput::qtKey(265) == Qt::Key_Up);
        assert(OverlayInput::qtKey(264) == Qt::Key_Down);
        assert(OverlayInput::qtKey(268) == Qt::Key_Home);
        assert(OverlayInput::qtKey(290) == Qt::Key_F1);
        assert(OverlayInput::qtKey(292) == Qt::Key_F3);
        assert(OverlayInput::qtKey(335) == Qt::Key_Enter);
        assert(OverlayInput::qtKey(-1) == 0 && OverlayInput::qtKey(999) == 0);
        assert(OverlayInput::qtModifiers(0x1 | 0x2) == (Qt::ShiftModifier | Qt::ControlModifier));
        assert(OverlayInput::qtModifiers(0x4 | 0x8) == (Qt::AltModifier | Qt::MetaModifier));

        assert(OverlayInput::pickBuffer(kNoBuffer, kNoBuffer) == 0);
        for (uint32_t p = 0; p < kBuffers; ++p)
            for (uint32_t r : {p, (p + 1) % kBuffers, kNoBuffer}) {
                const uint32_t b = OverlayInput::pickBuffer(p, r);
                assert(b < kBuffers && b != p && b != r);
            }

        auto fs = OverlayInput::frameSize(1920, 1080);
        assert(fs.width == 1920 && fs.height == 1080 && fs.scale > 1.07 && fs.scale < 1.09);
        fs = OverlayInput::frameSize(3840, 2160); // capped to 2560x1440, same aspect
        assert(fs.width == 2560 && fs.height == 1440);
        fs = OverlayInput::frameSize(3440, 1440);
        assert(fs.width <= int(kMaxWidth) && fs.height <= int(kMaxHeight) && fs.width == 2560);
        assert(OverlayInput::frameSize(0, 720).width == 0);
        assert(kFileSize == uint64_t(kBufferOffset) + uint64_t(kBufferStride) * kBuffers);
    }

    std::cout << "launcher_nxnative passed\n";

    // A game library's folder: one place for the game, saves, mods, logs and settings, and settings without sections,
    // which is how the library writes them. Last, because it holds for the whole process.
    {
        const QString lib = tmp.filePath("library");
        QDir().mkpath(lib + "/mods/onlinemod/plugin");
        QDir().mkpath(lib + "/mods/files/romfs");
        touch(lib + "/inkypaint.ini", "fps_limit = 60\nvsync = 1\n");
        Library::use(lib + "/", {"onlinemod", "files", "gone", ""});
        assert(Library::plugins() == QStringList{"onlinemod"});
        GamePaths lp;
        lp.data = Library::folder();
        assert(lp.workDir() == lib + "/work" && lp.saveDir() == lib + "/save" && lp.modsDir() == lib + "/mods");
        assert(lp.settings() == lib + "/inkypaint.ini" && GamePaths::logs() == lib + "/logs");
        GameSettings s;
        s.setPath(lp.settings());
        s.set("vsync", "0");
        s.set("shadows", "0");
        QFile ini(lp.settings());
        assert(ini.open(QIODevice::ReadOnly));
        assert(ini.readAll() == "fps_limit = 60\nvsync=0\nshadows=0\n");
    }

    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "game.h"
#include "gamesettings.h"
#include "grid0.h"
#include "grid0patches.h"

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

    std::cout << "launcher_nxnative passed\n";
    return 0;
}

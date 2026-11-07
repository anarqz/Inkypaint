// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "updater.h"
#include <QCoreApplication>
#include <QDebug>
#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return 1; } } while (0)
using namespace UpdateLogic;
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    // versions
    CHECK(newer("v0.2.1", "0.2.0") && newer("0.3.0", "0.2.9") && newer("v1.0", "0.9.9"));
    CHECK(!newer("v0.2.0", "0.2.0") && !newer("v0.1.9", "0.2.0") && !newer("0.2", "0.2.0"));
    CHECK(newer("v0.3.0", "0.3.0-rc1") && !newer("v0.3.0-rc2", "0.3.0"));
    // a Forgejo release
    const char* json = R"({"tag_name":"v0.2.1","html_url":"https://git.doughston.dev/GRID0-net/Inkypaint/releases/tag/v0.2.1",
        "body":"Fixes","draft":false,"prerelease":false,"assets":[
        {"name":"inkypaint-v0.2.1-windows-x86_64.zip","browser_download_url":"https://h/w.zip"},
        {"name":"inkypaint-v0.2.1-windows-x86_64-setup.exe","browser_download_url":"https://h/s.exe"},
        {"name":"inkypaint-v0.2.1-linux-x86_64.tar.gz","browser_download_url":"https://h/l.tgz"},
        {"name":"SHA256SUMS","browser_download_url":"https://h/sums"}]})";
    Release r = parseRelease(json);
    CHECK(r.valid() && r.tag == "v0.2.1" && r.notes == "Fixes" && r.assets.size() == 4);
    CHECK(packageAsset(r, "windows-x86_64.zip").url == "https://h/w.zip"); // the installer is not the zip
    CHECK(packageAsset(r, "linux-x86_64.tar.gz").url == "https://h/l.tgz");
    CHECK(packageAsset(r, "").url.isEmpty() && packageAsset(r, "macos-arm64.zip").url.isEmpty());
    CHECK(checksumAsset(r).url == "https://h/sums");
    CHECK(!parseRelease(R"({"tag_name":"v9","draft":true})").valid());
    CHECK(!parseRelease(R"({"tag_name":"v9","prerelease":true})").valid());
    CHECK(!parseRelease("not json").valid());
    // checksums
    QByteArray sums = "AB12  inkypaint-v0.2.1-linux-x86_64.tar.gz\ncd34 *inkypaint-v0.2.1-windows-x86_64.zip\n";
    CHECK(checksumOf(sums, "inkypaint-v0.2.1-linux-x86_64.tar.gz") == "ab12");
    CHECK(checksumOf(sums, "inkypaint-v0.2.1-windows-x86_64.zip") == "cd34");
    CHECK(checksumOf(sums, "other").isEmpty());
    // the swap scripts wait for the launcher, keep the old install until the new one is in place, and start the new one
    QString sh = swapScript(false, 4242, "/opt/in ky/inkypaint", "/opt/in ky/inkypaint.new", "inkypaint");
    CHECK(sh.contains("kill -0 4242") && sh.contains("'/opt/in ky/inkypaint.new'"));
    CHECK(sh.indexOf("kill -0") < sh.indexOf("mv ") && sh.contains("nohup '/opt/in ky/inkypaint'/inkypaint"));
    QString bat = swapScript(true, 1, "C:/Apps/inkypaint", "C:/Apps/inkypaint.new", "inkypaint.exe");
    CHECK(bat.contains("inkypaint.old") && bat.contains("goto retry") && bat.contains("start \"\"") && bat.contains("inkypaint.exe"));
    qInfo("PASS launcher updater: versions, Forgejo release, package choice, checksums and swap scripts");
    return 0;
}

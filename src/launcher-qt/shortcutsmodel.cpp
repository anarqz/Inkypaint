// SPDX-License-Identifier: GPL-3.0-or-later
#include "shortcutsmodel.h"
#include "shortcuts.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>

ShortcutsModel::ShortcutsModel(AppModel* app) : QObject(app), app_(app) {}

QVariantList ShortcutsModel::accounts() const {
    QStringList roots;
#ifdef Q_OS_WIN
    QSettings registry("HKEY_CURRENT_USER\\Software\\Valve\\Steam", QSettings::NativeFormat);
    roots << registry.value("SteamPath").toString();
#elif defined(Q_OS_MACOS)
    roots << QDir::homePath() + "/Library/Application Support/Steam";
#else
    roots << QDir::homePath() + "/.local/share/Steam" << QDir::homePath() + "/.steam/steam"
          << QDir::homePath() + "/.var/app/com.valvesoftware.Steam/.local/share/Steam";
#endif
    QVariantList result;
    QStringList seen;
    for (const auto& root : roots) {
        if (root.isEmpty()) continue;
        QDir users(root + "/userdata");
        for (const auto& id : users.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            bool ok; id.toULongLong(&ok); if (!ok || id == "0") continue;
            QString folder = QFileInfo(users.filePath(id)).canonicalFilePath();
            if (seen.contains(folder)) continue;
            seen << folder;
            result << QVariantMap{{"value", folder}, {"label", tr("Steam account %1").arg(id)}};
        }
    }
    return result;
}

QString ShortcutsModel::artwork() {
    QString folder = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
                     + "/artwork/" + (app_->raiders() ? "0400380020056000" : "0100C2500FC20000");
    QDir().mkpath(folder);
    QImage cover(folder + "/source.png");
    if (cover.isNull()) cover.load(app_->logo().toLocalFile());
    const QStringList names{"portrait.png", "landscape.png", "hero.png", "logo.png"};
    const QList<QSize> sizes{{600, 900}, {920, 430}, {1920, 620}, {640, 360}};
    for (int i = 0; i < names.size(); ++i) {
        QImage out(sizes[i], QImage::Format_ARGB32_Premultiplied);
        out.fill(i == 3 ? Qt::transparent : QColor("#201438"));
        QPainter p(&out);
        QRect area = out.rect().adjusted(30, 30, -30, -30);
        if (!cover.isNull()) {
            QImage scaled = cover.scaled(area.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            p.drawImage(QPoint((out.width() - scaled.width()) / 2, (out.height() - scaled.height()) / 2), scaled);
        } else {
            QFont font; font.setPixelSize(i == 0 ? 68 : 52); font.setBold(true); p.setFont(font); p.setPen(Qt::white);
            p.drawText(area, Qt::AlignCenter | Qt::TextWordWrap, app_->gameName());
        }
        p.end();
        if (!out.save(folder + "/" + names[i])) return {};
    }
    return folder;
}

void ShortcutsModel::desktop() {
    if (!app_->prepared() || busy_) return;
    QString folder = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    QDir().mkpath(folder);
#ifdef Q_OS_WIN
    QString extension = ".lnk";
#elif defined(Q_OS_MACOS)
    QString extension = ".app";
#else
    QString extension = ".desktop";
#endif
    QString destination = folder + "/" + app_->gameName() + " (Inkypaint)" + extension;
    QString art = artwork();
    char error[2048]{};
    int result = inky_desktop_shortcut(qUtf8Printable(QCoreApplication::applicationFilePath()), qUtf8Printable(app_->gameName()),
        app_->raiders() ? "0400380020056000" : "0100C2500FC20000", qUtf8Printable(app_->launchDataFolder()),
        qUtf8Printable(art + "/portrait.png"), qUtf8Printable(destination), error, sizeof error);
    status_ = result ? UiMessage(QString::fromUtf8(error)) : uiMessage("Created %1", destination);
    emit changed();
}

void ShortcutsModel::chooseArtwork(const QUrl& image) {
    if (busy_) return;
    QImage source(image.toLocalFile());
    if (source.isNull()) { status_ = uiMessage("Choose a readable game artwork image."); emit changed(); return; }
    auto folder = artwork();
    status_ = !folder.isEmpty() && source.save(folder + "/source.png") ? uiMessage("Artwork selected. Add to Steam to apply it.") : uiMessage("Could not save artwork.");
    emit changed();
}

void ShortcutsModel::exportSteam(const QString& account) {
    QString art = artwork();
    char error[2048]{};
    int result = art.isEmpty() ? 1 : inky_steam_shortcut(qUtf8Printable(QCoreApplication::applicationFilePath()), qUtf8Printable(app_->gameName()),
        app_->raiders() ? "0400380020056000" : "0100C2500FC20000", qUtf8Printable(app_->launchDataFolder()),
        qUtf8Printable(art + "/portrait.png"), qUtf8Printable(QUrl(account).isLocalFile() ? QUrl(account).toLocalFile() : account),
        qUtf8Printable(art), error, sizeof error);
    status_ = result ? (art.isEmpty() ? uiMessage("Could not save artwork.") : UiMessage(QString::fromUtf8(error))) : uiMessage("Added to Steam with artwork. Start Steam to play.");
    busy_ = false;
    emit changed();
}

void ShortcutsModel::steam(const QString& account) {
    if (!app_->prepared() || busy_) return;
    if (account.isEmpty()) { status_ = uiMessage("Select a Steam account or choose its userdata folder."); emit changed(); return; }
    if (inky_steam_running()) { status_ = uiMessage("Exit Steam completely, then add the game again."); emit changed(); return; }
    busy_ = true;
    status_ = uiMessage("Finding game artwork…");
    emit changed();
    const QString title = app_->raiders() ? "Splatoon_Raiders" : "Splatoon_3";
    const int game = app_->gameIndex();
    auto* network = new QNetworkAccessManager(this);
    QNetworkRequest request(QUrl("https://en.wikipedia.org/w/api.php?action=query&format=json&prop=pageimages&piprop=thumbnail&pithumbsize=1000&titles=" + title));
    request.setRawHeader("User-Agent", "Inkypaint/" + AppModel::version().toUtf8() + " (game artwork)");
    request.setTransferTimeout(10000);
    auto* reply = network->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, network, account, game] {
        if (app_->gameIndex() != game) { busy_ = false; status_ = uiMessage("Game changed. Add it again."); network->deleteLater(); emit changed(); return; }
        const auto pages = QJsonDocument::fromJson(reply->readAll()).object().value("query").toObject().value("pages").toObject();
        QString url;
        for (auto it = pages.begin(); it != pages.end(); ++it) url = it.value().toObject().value("thumbnail").toObject().value("source").toString();
        reply->deleteLater();
        // Prefer an image the player selected; only fetch artwork over HTTPS from Wikimedia.
        if (QFileInfo::exists(artwork() + "/source.png") || !QUrl(url).host().endsWith(".wikimedia.org") || QUrl(url).scheme() != "https") {
            network->deleteLater(); exportSteam(account); return;
        }
        QNetworkRequest imageRequest{QUrl(url)}; imageRequest.setTransferTimeout(10000);
        auto* image = network->get(imageRequest);
        connect(image, &QNetworkReply::finished, this, [this, image, network, account, game] {
            if (app_->gameIndex() != game) { busy_ = false; status_ = uiMessage("Game changed. Add it again."); network->deleteLater(); emit changed(); return; }
            QImage cover;
            if (image->error() == QNetworkReply::NoError && image->bytesAvailable() <= 16 * 1024 * 1024 && cover.loadFromData(image->readAll()))
                cover.save(artwork() + "/source.png");
            network->deleteLater(); exportSteam(account);
        });
    });
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "tray.h"

#include "appmodel.h"

#include <QAction>
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QQuickWindow>
#include <QSettings>
#include <QSystemTrayIcon>
#include <QTimer>

LauncherTray::LauncherTray(AppModel* model, QObject* parent) : QObject(parent), model_(model) {
    closeToTray_ = QSettings().value("closeToTray", true).toBool();
    told_ = QSettings().value("closeToTrayTold", false).toBool();
    available_ = QSystemTrayIcon::isSystemTrayAvailable();
    if (!available_) return;

    menu_ = new QMenu;
    open_ = menu_->addAction(QString(), this, &LauncherTray::showWindow);
    play_ = menu_->addAction(QString(), this, [this] {
        if (model_->playing()) model_->stop();
        else {
            model_->play();
            if (!model_->playing() && !model_->launching()) showWindow(); // it says why
        }
    });
    menu_->addSeparator();
    online_ = menu_->addAction(QString(), this, [this] {
        model_->setPane(QStringLiteral("online"));
        showWindow();
    });
    settings_ = menu_->addAction(QString(), this, [this] {
        model_->setPane(QStringLiteral("settings"));
        showWindow();
    });
    menu_->addSeparator();
    quit_ = menu_->addAction(QString(), this, &LauncherTray::requestQuit);

    icon_ = new QSystemTrayIcon(QIcon(QStringLiteral(":/inkypaint/assets/AppIcon.png")), this);
    icon_->setContextMenu(menu_);
    connect(icon_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason why) {
        if (why != QSystemTrayIcon::Trigger && why != QSystemTrayIcon::DoubleClick) return;
        if (window_ && window_->isVisible() && window_->visibility() != QWindow::Minimized && window_->isActive())
            window_->hide();
        else
            showWindow();
    });
    connect(model_, &AppModel::changed, this, &LauncherTray::refreshMenu);
    connect(model_, &AppModel::languageChanged, this, &LauncherTray::refreshMenu);
    refreshMenu();
    icon_->setVisible(closeToTray_);
    QGuiApplication::setQuitOnLastWindowClosed(!active());
}

LauncherTray::~LauncherTray() {
    delete menu_;
}

void LauncherTray::attach(QQuickWindow* window) {
    window_ = window;
}

void LauncherTray::setCloseToTray(bool on) {
    if (closeToTray_ == on) return;
    closeToTray_ = on;
    QSettings().setValue("closeToTray", on);
    if (icon_) icon_->setVisible(on);
    QGuiApplication::setQuitOnLastWindowClosed(!active());
    emit changed();
}

void LauncherTray::refreshMenu() {
    if (!icon_) return;
    open_->setText(tr("Open inkypaint"));
    play_->setText(model_->playing() ? tr("Stop %1").arg(model_->gameName()) : tr("Play %1").arg(model_->gameName()));
    play_->setEnabled(model_->playing() || (model_->prepared() && !model_->launching()));
    online_->setText(tr("Online"));
    settings_->setText(tr("Settings"));
    quit_->setText(tr("Quit inkypaint"));
    icon_->setToolTip(QStringLiteral("inkypaint — ") + model_->statusLine());
}

void LauncherTray::windowHidden() {
    if (told_ || !icon_) return;
    told_ = true;
    QSettings().setValue("closeToTrayTold", true);
    icon_->showMessage(QStringLiteral("inkypaint"),
                       tr("inkypaint is still running here. Right-click the icon to quit."),
                       QSystemTrayIcon::Information, 6000);
}

void LauncherTray::showWindow() {
    if (!window_) return;
    if (model_->gamingMode()) window_->showFullScreen();
    else if (window_->visibility() == QWindow::Minimized || !window_->isVisible()) window_->showNormal();
    window_->raise();
    window_->requestActivate();
}

void LauncherTray::minimizeWindow() {
    if (!window_) return;
    if (active() || model_->gamingMode()) window_->hide();
    else window_->showMinimized();
}

void LauncherTray::requestQuit() {
    if (model_->playing()) {
        showWindow();
        emit quitConfirmRequested();
        return;
    }
    quitNow();
}

void LauncherTray::quitNow() {
    if (!model_->playing()) {
        QCoreApplication::quit();
        return;
    }
    // AppModel::stop ends the game, killing it after 5 s if it does not exit.
    model_->stop();
    auto* wait = new QTimer(this);
    wait->setInterval(100);
    connect(wait, &QTimer::timeout, this, [this, wait, waited = 0]() mutable {
        if (!model_->playing() || (waited += 100) > 7000) {
            wait->stop();
            QCoreApplication::quit();
        }
    });
    wait->start();
}

bool LauncherTray::claimSingleInstance(QObject* owner, std::function<void()> activate) {
    if (!qEnvironmentVariableIsEmpty("INKYPAINT_SCREENSHOT") || !qEnvironmentVariableIsEmpty("INKYPAINT_OVERLAY_SELFTEST"))
        return true;
    // Per user and per settings location, so a portable copy with its own
    // settings is its own instance.
    const QByteArray key = QCryptographicHash::hash(
        (QDir::homePath() + QLatin1Char('|') + QSettings().fileName()).toUtf8(), QCryptographicHash::Sha1).toHex().left(16);
    const QString name = QStringLiteral("inkypaint-launcher-") + QString::fromLatin1(key);

    QLocalSocket probe;
    probe.connectToServer(name);
    if (probe.waitForConnected(500)) {
        probe.write("show\n");
        probe.waitForBytesWritten(500);
        probe.disconnectFromServer();
        return false;
    }

    auto* server = new QLocalServer(owner);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server->listen(name)) {
        // A server file left by a launcher that crashed.
        QLocalServer::removeServer(name);
        server->listen(name);
    }
    QObject::connect(server, &QLocalServer::newConnection, server, [server, activate] {
        while (QLocalSocket* peer = server->nextPendingConnection()) {
            QObject::connect(peer, &QLocalSocket::readyRead, peer, [peer, activate] {
                if (peer->readAll().startsWith("show")) activate();
                peer->disconnectFromServer();
            });
            QObject::connect(peer, &QLocalSocket::disconnected, peer, &QObject::deleteLater);
        }
    });
    return true;
}

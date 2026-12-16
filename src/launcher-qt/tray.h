// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once

#include <QObject>
#include <QPointer>
#include <functional>

class AppModel;
class QAction;
class QLocalServer;
class QMenu;
class QQuickWindow;
class QSystemTrayIcon;

// The launcher's tray icon. With it, closing the window hides the launcher
// instead of quitting, and minimizing while playing takes it off the taskbar.
// Without a tray (stock GNOME has none, nor does a headless run), the window
// closes and minimizes as before.
class LauncherTray : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool closeToTray READ closeToTray WRITE setCloseToTray NOTIFY changed)
    Q_PROPERTY(bool active READ active NOTIFY changed)

public:
    LauncherTray(AppModel* model, QObject* parent = nullptr);
    ~LauncherTray() override;

    void attach(QQuickWindow* window);

    bool available() const { return available_; }
    bool closeToTray() const { return closeToTray_; }
    void setCloseToTray(bool on);
    bool active() const { return available_ && closeToTray_; }

    // The window was hidden into the tray. The first time, the tray says so.
    Q_INVOKABLE void windowHidden();
    Q_INVOKABLE void showWindow();
    // Quit, or, while a game runs, ask first through quitConfirmRequested.
    Q_INVOKABLE void requestQuit();
    // Stop the game if it runs, then quit once it has ended.
    Q_INVOKABLE void quitNow();

    // Hide or minimize for AppModel::minimizeRequested.
    void minimizeWindow();

    // One launcher per user: a second start asks the first to show itself and
    // returns false. INKYPAINT_SCREENSHOT runs (the packager's check) skip it.
    static bool claimSingleInstance(QObject* owner, std::function<void()> activate);

signals:
    void changed();
    void quitConfirmRequested();

private:
    void refreshMenu();

    AppModel* model_;
    QPointer<QQuickWindow> window_;
    QSystemTrayIcon* icon_ = nullptr;
    QMenu* menu_ = nullptr;
    QAction* open_ = nullptr;
    QAction* play_ = nullptr;
    QAction* online_ = nullptr;
    QAction* settings_ = nullptr;
    QAction* quit_ = nullptr;
    bool available_ = false;
    bool closeToTray_ = true;
    bool told_ = false;
};

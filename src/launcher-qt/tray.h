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
    Q_PROPERTY(bool quiet READ quiet NOTIFY changed)

public:
    LauncherTray(AppModel* model, QObject* parent = nullptr);
    ~LauncherTray() override;

    void attach(QQuickWindow* window);

    bool available() const { return available_; }
    bool closeToTray() const { return closeToTray_; }
    void setCloseToTray(bool on);
    bool active() const { return available_ && closeToTray_; }

    // The launcher only accompanies the game (its overlay, its end): no window, and it ends with the game.
    // So a library's Play starts it, and so it goes on when the player closes the window during a game.
    bool quiet() const { return quiet_; }
    void setQuiet(bool on);
    // The window is closing. True: hide it instead.
    Q_INVOKABLE bool keepRunning();
    // The game ended: the window comes back, or a quiet launcher ends too.
    void gameOver();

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
    // With `play`, the second start asks for the game instead, and waits until it has ended.
    static bool claimSingleInstance(QObject* owner, bool play, std::function<void()> activate,
                                    std::function<void(QObject* until, std::function<void()> ended)> playFor);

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
    bool quiet_ = false;
};

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once
#include <QObject>
#include <QTimer>
#include <QQuickWindow>
#include <SDL3/SDL.h>
#include <vector>

// SDL owns only gamepads here; Qt keeps its video/event loop. The pads are
// open only while the launcher is the active app and its window is shown, so
// the game owns them while it plays (the in-game overlay gets its controller
// input from the game instead). Buttons become FocusNav actions.
class ControllerInput : public QObject {
public:
    explicit ControllerInput(QQuickWindow* window);
    ~ControllerInput();

    /// One pad the launcher has open. guid is SDL's GUID string ("" when SDL is too
    /// old to give one) and serial the pad's own serial number ("" when it has none);
    /// together with the name they identify it for the joystick calibration file.
    struct OpenPad {
        SDL_JoystickID id = 0;
        QString name;
        QString guid;
        QString serial;
    };
    /// The pads open right now. Empty while the launcher is suspended, which is while
    /// the game or another app has focus (the game owns the pads then).
    std::vector<OpenPad> openPads() const;
    /// The raw axes of an open pad as SDL reports them, x right and y down, each in
    /// [-1, 1] with SDL's own scaling. False when the launcher does not have this pad
    /// open right now.
    bool readStick(SDL_JoystickID id, bool left, float& x, float& y) const;
private:
    void poll();
    void open(SDL_JoystickID id);
    void closePads();
    QQuickWindow* window_;
    QTimer timer_;
    std::vector<SDL_Gamepad*> pads_;
    bool initialized_ = false;
    bool suspended_ = false;
    int held_ = -1;
    quint64 nextRepeat_ = 0;
};

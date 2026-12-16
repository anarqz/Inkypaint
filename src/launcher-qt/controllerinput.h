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

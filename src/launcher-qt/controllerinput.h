// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QObject>
#include <QTimer>
#include <QQuickWindow>
#include <SDL3/SDL.h>
#include <vector>

// SDL owns only gamepads here; Qt keeps its video/event loop.
class ControllerInput : public QObject {
public:
    explicit ControllerInput(QQuickWindow* window);
    ~ControllerInput();
private:
    void poll();
    void key(int code, Qt::KeyboardModifiers modifiers = Qt::NoModifier);
    void direction(int code);
    void open(SDL_JoystickID id);
    void closePads();
    QQuickWindow* window_;
    QTimer timer_;
    std::vector<SDL_Gamepad*> pads_;
    bool initialized_ = false;
    bool suspended_ = false;
    int held_ = 0;
    quint64 nextRepeat_ = 0;
};

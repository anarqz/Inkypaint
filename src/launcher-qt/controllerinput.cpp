// SPDX-License-Identifier: GPL-3.0-or-later
#include "controllerinput.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QQuickItem>
#include <QDebug>
#include <limits>
#include <cmath>
#include <algorithm>

ControllerInput::ControllerInput(QQuickWindow* window) : QObject(window), window_(window) {
    SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1", SDL_HINT_DEFAULT);
    initialized_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (!initialized_) { qWarning() << "Controller navigation unavailable:" << SDL_GetError(); return; }
    int count = 0;
    auto* ids = SDL_GetGamepads(&count);
    for (int i = 0; i < count; ++i) open(ids[i]);
    SDL_free(ids);
    timer_.setInterval(16);
    connect(&timer_, &QTimer::timeout, this, &ControllerInput::poll);
    timer_.start();
}
void ControllerInput::open(SDL_JoystickID id) {
    if (pads_.size() >= 8) return;
    for (auto* pad : pads_) if (SDL_GetGamepadID(pad) == id) return;
    if (auto* pad = SDL_OpenGamepad(id)) pads_.push_back(pad);
}
void ControllerInput::closePads() {
    for (auto* pad : pads_) SDL_CloseGamepad(pad);
    pads_.clear(); held_ = 0;
}
ControllerInput::~ControllerInput() {
    closePads();
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}
void ControllerInput::key(int code, Qt::KeyboardModifiers modifiers) {
    QKeyEvent down(QEvent::KeyPress, code, modifiers), up(QEvent::KeyRelease, code, modifiers);
    QCoreApplication::sendEvent(window_, &down);
    QCoreApplication::sendEvent(window_, &up);
}
void ControllerInput::direction(int code) {
    auto* focus = window_->activeFocusItem();
    // Controls that edit a value should keep their normal keyboard semantics.
    if (focus && (focus->inherits("QQuickComboBox") || focus->inherits("QQuickSlider")
                  || focus->inherits("QQuickSpinBox") || focus->inherits("QQuickTextInput")
                  || focus->inherits("QQuickTextEdit") || focus->inherits("QQuickItemDelegate"))) {
        if (code == Qt::Key_Left || code == Qt::Key_Right || focus->inherits("QQuickItemDelegate")
            || focus->property("pressed").toBool() || focus->property("popup").value<QObject*>()) {
            key(code); return;
        }
    }
    // Traverse the same focus chain as Tab. This also respects the active modal popup.
    const bool backwards = code == Qt::Key_Up || code == Qt::Key_Left;
    key(backwards ? Qt::Key_Backtab : Qt::Key_Tab, backwards ? Qt::ShiftModifier : Qt::NoModifier);
}
void ControllerInput::poll() {
    // Release HID handles while the game/another app owns focus. The runtime can then claim
    // Steam/Deck devices exclusively and no launcher navigation leaks into gameplay.
    bool active = QGuiApplication::applicationState() == Qt::ApplicationActive && window_->isVisible();
    if (!active && !suspended_) { closePads(); suspended_ = true; }
    if (active && suspended_) {
        int count = 0; auto* ids = SDL_GetGamepads(&count);
        for (int i = 0; i < count; ++i) open(ids[i]);
        SDL_free(ids); suspended_ = false;
    }
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_GAMEPAD_ADDED && active) open(event.gdevice.which);
        if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
            auto it = std::find_if(pads_.begin(), pads_.end(), [&](auto* p) { return SDL_GetGamepadID(p) == event.gdevice.which; });
            if (it != pads_.end()) { SDL_CloseGamepad(*it); pads_.erase(it); }
            held_ = 0;
        }
        if (!active || event.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN) continue;
        auto* pad = SDL_GetGamepadFromID(event.gbutton.which);
        switch (event.gbutton.button) {
        case SDL_GAMEPAD_BUTTON_SOUTH:
        case SDL_GAMEPAD_BUTTON_EAST: {
            auto label = SDL_GetGamepadButtonLabel(pad, SDL_GamepadButton(event.gbutton.button));
            bool accept = label == SDL_GAMEPAD_BUTTON_LABEL_A || label == SDL_GAMEPAD_BUTTON_LABEL_CROSS;
            if (label != SDL_GAMEPAD_BUTTON_LABEL_A && label != SDL_GAMEPAD_BUTTON_LABEL_B
                && label != SDL_GAMEPAD_BUTTON_LABEL_CROSS && label != SDL_GAMEPAD_BUTTON_LABEL_CIRCLE)
                accept = event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH;
            auto* focus = window_->activeFocusItem();
            key(accept ? (focus && (focus->inherits("QQuickTextInput") || focus->inherits("QQuickTextEdit")) ? Qt::Key_Return : Qt::Key_Space) : Qt::Key_Escape);
            break;
        }
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: key(Qt::Key_Backtab, Qt::ShiftModifier); break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: key(Qt::Key_Tab); break;
        case SDL_GAMEPAD_BUTTON_BACK: key(Qt::Key_Escape); break;
        default: break;
        }
    }
    int directionKey = 0;
    if (active) for (auto* pad : pads_) {
        const int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -18000) directionKey = Qt::Key_Up;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > 18000) directionKey = Qt::Key_Down;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -18000) directionKey = Qt::Key_Left;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > 18000) directionKey = Qt::Key_Right;
        if (directionKey) break;
    }
    auto now = SDL_GetTicks();
    if (directionKey && (directionKey != held_ || now >= nextRepeat_)) {
        direction(directionKey);
        nextRepeat_ = now + (directionKey != held_ ? 400 : 100);
    }
    held_ = directionKey;
}

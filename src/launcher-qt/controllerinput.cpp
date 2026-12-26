// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "controllerinput.h"
#include "focusnav.h"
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
    pads_.clear(); held_ = -1;
}
std::vector<ControllerInput::OpenPad> ControllerInput::openPads() const {
    std::vector<OpenPad> out;
    out.reserve(pads_.size());
    for (auto* pad : pads_) {
        OpenPad info;
        info.id = SDL_GetGamepadID(pad);
        if (const char* name = SDL_GetGamepadName(pad)) info.name = QString::fromUtf8(name);
        if (info.name.isEmpty()) info.name = QStringLiteral("Gamepad");
        char guid[40]{};
        SDL_GUIDToString(SDL_GetGamepadGUIDForID(info.id), guid, sizeof(guid));
        info.guid = QString::fromLatin1(guid);
        if (const char* serial = SDL_GetGamepadSerial(pad)) info.serial = QString::fromLatin1(serial);
        out.push_back(std::move(info));
    }
    return out;
}
bool ControllerInput::readStick(SDL_JoystickID id, bool left, float& x, float& y) const {
    for (auto* pad : pads_) {
        if (SDL_GetGamepadID(pad) != id) continue;
        // The same normalization the game's SDL3 poll path uses, so what is collected
        // here is what the runtime will see at run time.
        const auto axis = [pad](SDL_GamepadAxis a) -> float {
            const Sint16 raw = SDL_GetGamepadAxis(pad, a);
            return raw >= 0 ? static_cast<float>(raw) / 32767.0f
                            : static_cast<float>(raw) / 32768.0f;
        };
        x = axis(left ? SDL_GAMEPAD_AXIS_LEFTX : SDL_GAMEPAD_AXIS_RIGHTX);
        y = axis(left ? SDL_GAMEPAD_AXIS_LEFTY : SDL_GAMEPAD_AXIS_RIGHTY);
        return true;
    }
    return false;
}
ControllerInput::~ControllerInput() {
    closePads();
    if (initialized_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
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
            held_ = -1;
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
            FocusNav::send(window_, accept ? FocusNav::Accept : FocusNav::Back);
            break;
        }
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: FocusNav::send(window_, FocusNav::PrevTab); break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: FocusNav::send(window_, FocusNav::NextTab); break;
        case SDL_GAMEPAD_BUTTON_BACK: FocusNav::send(window_, FocusNav::Back); break;
        default: break;
        }
    }
    int directionKey = -1;
    if (active) for (auto* pad : pads_) {
        const int x = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY);
        if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP) || y < -18000) directionKey = FocusNav::Up;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN) || y > 18000) directionKey = FocusNav::Down;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT) || x < -18000) directionKey = FocusNav::Left;
        else if (SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || x > 18000) directionKey = FocusNav::Right;
        if (directionKey >= 0) break;
    }
    auto now = SDL_GetTicks();
    if (directionKey >= 0 && (directionKey != held_ || now >= nextRepeat_)) {
        FocusNav::send(window_, FocusNav::Action(directionKey));
        nextRepeat_ = now + (directionKey != held_ ? 400 : 100);
    }
    held_ = directionKey;
}

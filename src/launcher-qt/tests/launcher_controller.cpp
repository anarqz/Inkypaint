// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "controllerinput.h"
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QEventLoop>
#include <QTimer>
#include <QDebug>
#define CHECK(x) do { if (!(x)) { qCritical() << __LINE__ << #x; return 1; } } while (0)
static void settle() { QEventLoop loop; QTimer::singleShot(70, &loop, &QEventLoop::quit); loop.exec(); }
int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QQmlApplicationEngine engine;
    engine.loadData(R"(
        import QtQuick
        import QtQuick.Controls.Basic
        ApplicationWindow {
            width: 500; height: 400; visible: true
            property int clicks: 0
            Button { objectName: "first"; x: 20; y: 20; text: "First"; onClicked: clicks++ }
            Button { objectName: "second"; x: 20; y: 80; text: "Second"; onClicked: clicks++ }
            Popup {
                objectName: "popup"; modal: true; focus: true
                onOpened: modal.forceActiveFocus()
                Button { id: modal; objectName: "modal"; text: "Modal"; onClicked: clicks++ }
            }
        }
    )");
    CHECK(!engine.rootObjects().isEmpty());
    auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    CHECK(window);
    ControllerInput input(window);
    window->requestActivate(); settle();
    CHECK(QGuiApplication::applicationState() == Qt::ApplicationActive);
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id = 0x045e; desc.product_id = 0x028e;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT; desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = "Launcher virtual Xbox controller";
    auto id = SDL_AttachVirtualJoystick(&desc); CHECK(id);
    auto* joystick = SDL_OpenJoystick(id); CHECK(joystick);
    settle(); CHECK(SDL_GetGamepadFromID(id));
    auto press = [&](SDL_GamepadButton button) {
        SDL_SetJoystickVirtualButton(joystick, button, true); settle();
        SDL_SetJoystickVirtualButton(joystick, button, false); settle();
    };
    auto* first = window->findChild<QQuickItem*>("first");
    auto* second = window->findChild<QQuickItem*>("second");
    CHECK(first && second);
    first->forceActiveFocus();
    press(SDL_GAMEPAD_BUTTON_SOUTH);
    CHECK(window->property("clicks").toInt() == 1);
    press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    CHECK(second->hasActiveFocus());
    press(SDL_GAMEPAD_BUTTON_SOUTH);
    CHECK(window->property("clicks").toInt() == 2);
    press(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
    CHECK(first->hasActiveFocus());
    auto* popup = window->findChild<QObject*>("popup"); CHECK(popup);
    CHECK(QMetaObject::invokeMethod(popup, "open")); settle();
    press(SDL_GAMEPAD_BUTTON_SOUTH);
    CHECK(window->property("clicks").toInt() == 3);
    press(SDL_GAMEPAD_BUTTON_EAST);
    CHECK(!popup->property("opened").toBool());
    window->hide(); settle();
    CHECK(!SDL_GetGamepadFromID(id)); // the launcher releases the gamepad for the runtime
    SDL_CloseJoystick(joystick);
    SDL_DetachVirtualJoystick(id);
    qInfo("Controller activation, focus, modal dialogs and handle release passed");
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once

class QQuickWindow;

// Controller navigation for a Qt Quick window, as key events into the
// window's own focus model: directions walk the Tab focus chain (controls
// that edit a value keep their arrow keys), Accept presses the focused
// control (Space, or Return in a text field), Back is Escape, and the
// shoulder buttons are Backtab / Tab. One implementation, two sources: SDL
// gamepads for the launcher window (ControllerInput) and the game's Nav
// events for the offscreen in-game overlay (OverlayHost).
namespace FocusNav {
enum Action { Up, Down, Left, Right, Accept, Back, PrevTab, NextTab };
void send(QQuickWindow* window, Action action);
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "focusnav.h"
#include <QCoreApplication>
#include <QKeyEvent>
#include <QQuickItem>
#include <QQuickWindow>

namespace {
void key(QQuickWindow* window, int code, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QKeyEvent down(QEvent::KeyPress, code, modifiers), up(QEvent::KeyRelease, code, modifiers);
    QCoreApplication::sendEvent(window, &down);
    QCoreApplication::sendEvent(window, &up);
}
bool editsText(const QQuickItem* item) {
    return item && (item->inherits("QQuickTextInput") || item->inherits("QQuickTextEdit"));
}
}

void FocusNav::send(QQuickWindow* window, Action action) {
    if (!window) return;
    QQuickItem* focus = window->activeFocusItem();
    switch (action) {
    case Up: case Down: case Left: case Right: {
        const int code = action == Up ? Qt::Key_Up : action == Down ? Qt::Key_Down
                       : action == Left ? Qt::Key_Left : Qt::Key_Right;
        // Controls that edit a value keep their normal keyboard semantics.
        if (focus && (focus->inherits("QQuickComboBox") || focus->inherits("QQuickSlider")
                      || focus->inherits("QQuickSpinBox") || editsText(focus)
                      || focus->inherits("QQuickItemDelegate"))) {
            if (code == Qt::Key_Left || code == Qt::Key_Right || focus->inherits("QQuickItemDelegate")
                || focus->property("pressed").toBool() || focus->property("popup").value<QObject*>()) {
                key(window, code);
                return;
            }
        }
        // Traverse the same focus chain as Tab. This also respects the active modal popup.
        const bool backwards = action == Up || action == Left;
        key(window, backwards ? Qt::Key_Backtab : Qt::Key_Tab, backwards ? Qt::ShiftModifier : Qt::NoModifier);
        return;
    }
    case Accept: key(window, editsText(focus) ? Qt::Key_Return : Qt::Key_Space); return;
    case Back: key(window, Qt::Key_Escape); return;
    case PrevTab: key(window, Qt::Key_Backtab, Qt::ShiftModifier); return;
    case NextTab: key(window, Qt::Key_Tab); return;
    }
}

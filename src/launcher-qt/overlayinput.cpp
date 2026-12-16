// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#include "overlayinput.h"
#include "overlay_shm.h"
#include <QtMath>
#include <algorithm>

namespace OverlayInput {

int qtKey(int k) {
    // Printable keys share ASCII: GLFW_KEY_A is 'A', GLFW_KEY_0 is '0'.
    if (k == 32) return Qt::Key_Space;
    if ((k >= 39 && k <= 57) || k == 59 || k == 61 || (k >= 65 && k <= 93) || k == 96) return k;
    if (k >= 290 && k <= 314) return Qt::Key_F1 + (k - 290);   // F1..F25
    if (k >= 320 && k <= 329) return Qt::Key_0 + (k - 320);    // keypad digits
    switch (k) {
    case 256: return Qt::Key_Escape;
    case 257: return Qt::Key_Return;
    case 258: return Qt::Key_Tab;
    case 259: return Qt::Key_Backspace;
    case 260: return Qt::Key_Insert;
    case 261: return Qt::Key_Delete;
    case 262: return Qt::Key_Right;
    case 263: return Qt::Key_Left;
    case 264: return Qt::Key_Down;
    case 265: return Qt::Key_Up;
    case 266: return Qt::Key_PageUp;
    case 267: return Qt::Key_PageDown;
    case 268: return Qt::Key_Home;
    case 269: return Qt::Key_End;
    case 335: return Qt::Key_Enter;
    case 340: case 344: return Qt::Key_Shift;
    case 341: case 345: return Qt::Key_Control;
    case 342: case 346: return Qt::Key_Alt;
    case 343: case 347: return Qt::Key_Meta;
    default: return 0;
    }
}

Qt::KeyboardModifiers qtModifiers(uint32_t m) {
    Qt::KeyboardModifiers out;
    if (m & 0x1) out |= Qt::ShiftModifier;
    if (m & 0x2) out |= Qt::ControlModifier;
    if (m & 0x4) out |= Qt::AltModifier;
    if (m & 0x8) out |= Qt::MetaModifier;
    return out;
}

uint32_t pickBuffer(uint32_t published, uint32_t reading) {
    for (uint32_t i = 0; i < inky_overlay::kBuffers; ++i)
        if (i != published && i != reading) return i;
    return inky_overlay::kNoBuffer;
}

FrameSize frameSize(uint32_t vw, uint32_t vh) {
    FrameSize f;
    if (vw == 0 || vh == 0) return f;
    const qreal fit = std::min({1.0, qreal(inky_overlay::kMaxWidth) / vw, qreal(inky_overlay::kMaxHeight) / vh});
    f.width = std::max(1, int(std::floor(vw * fit)));
    f.height = std::max(1, int(std::floor(vh * fit)));
    // Logical height near 1000 px: 1080p draws at 1.08, 1440p at 1.44, and a
    // small window never shrinks text below the launcher's own size.
    f.scale = std::clamp(f.height / 1000.0, 0.75, 2.0);
    return f;
}

} // namespace OverlayInput

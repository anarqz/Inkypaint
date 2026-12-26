// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the inkypaint contributors
#pragma once

// The in-game overlay's pure pieces, without Qt Quick, so the launcher test
// can check them: GLFW keys and mods from the game into Qt's, and which
// buffer the launcher may write next (dm/pc/overlay/overlay_shm.h).

#include <QString>
#include <QtGlobal>
#include <cstdint>

namespace OverlayInput {

// A GLFW key code as a Qt::Key, or 0 when Qt has none.
int qtKey(int glfwKey);
// GLFW_MOD_* bits as Qt::KeyboardModifiers.
Qt::KeyboardModifiers qtModifiers(uint32_t glfwMods);
// A buffer that is neither published nor being read. With three buffers
// one is always free.
uint32_t pickBuffer(uint32_t published, uint32_t reading);

// The overlay frame for a game view: at most kMaxWidth x kMaxHeight with the
// view's aspect, and the scale that gives a logical height near 1000 px.
struct FrameSize {
    int width = 0, height = 0;
    qreal scale = 1;
};
FrameSize frameSize(uint32_t viewWidth, uint32_t viewHeight);

} // namespace OverlayInput

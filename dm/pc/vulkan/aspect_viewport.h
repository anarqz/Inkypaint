// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace nvk {

struct AspectViewport {
    float x, y, width, height;
};

// Fit a picture inside a viewport, staying centered in that coordinate system.
inline AspectViewport fit_aspect(AspectViewport box, float aspect) {
    if (box.width <= 0.0f || box.height <= 0.0f || aspect <= 0.0f) return box;
    if (box.width > box.height * aspect) {
        const float width = box.height * aspect;
        box.x += (box.width - width) * 0.5f;
        box.width = width;
    } else {
        const float height = box.width / aspect;
        box.y += (box.height - height) * 0.5f;
        box.height = height;
    }
    return box;
}

inline AspectViewport map_viewport(AspectViewport box, AspectViewport from, AspectViewport to) {
    const float sx = to.width / from.width;
    const float sy = to.height / from.height;
    return {to.x + (box.x - from.x) * sx, to.y + (box.y - from.y) * sy,
            box.width * sx, box.height * sy};
}

} // namespace nvk

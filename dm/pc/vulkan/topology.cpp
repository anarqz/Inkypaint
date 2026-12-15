// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from kart-recomp v0.2.1 (MIXIDtheSilly and contributors).
#include "topology.h"
#include "nvn.h"

namespace nvk {

Topology topology(u32 v) {
    Topology t{VK_PRIMITIVE_TOPOLOGY_POINT_LIST, true, 0, false, false, false, false};
    switch (v) {
    case NVN_DRAW_PRIMITIVE_POINTS: t.topo = VK_PRIMITIVE_TOPOLOGY_POINT_LIST; break;
    case NVN_DRAW_PRIMITIVE_LINES: t.topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST; break;
    case NVN_DRAW_PRIMITIVE_LINE_LOOP: t.topo = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; t.line_loop = true; break;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP: t.topo = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLES: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_FAN: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; t.fan = true; break;
    case NVN_DRAW_PRIMITIVE_QUADS: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; t.quads = true; break;
    case NVN_DRAW_PRIMITIVE_QUAD_STRIP: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; t.quad_strip = true; break;
    case NVN_DRAW_PRIMITIVE_POLYGON: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN; t.fan = true; break;   // a GL polygon is a fan
    case NVN_DRAW_PRIMITIVE_LINES_ADJACENCY: t.topo = VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY; break;
    case NVN_DRAW_PRIMITIVE_LINE_STRIP_ADJACENCY: t.topo = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLES_ADJACENCY: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY; break;
    case NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP_ADJACENCY: t.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY; break;
    case NVN_DRAW_PRIMITIVE_PATCHES: t.topo = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST; break;
    default: t.supported = false; break;
    }
    return t;
}

}  // namespace nvk

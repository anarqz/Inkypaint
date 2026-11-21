// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from kart-recomp v0.2.1 (MIXIDtheSilly and contributors).
#pragma once

#include <cstdint>
#include <vulkan/vulkan.h>

namespace nvk {

using u32 = uint32_t;

struct Topology {
    VkPrimitiveTopology topo;
    bool supported;        // false: no mapping at all (unknown value)
    u32 patch_vertices;    // PATCHES: 0, the count comes from SetPatchSize
    bool quads;            // QUADS: draw as triangle list through a generated index buffer (0 1 2, 0 2 3 per quad)
    bool quad_strip;       // QUAD_STRIP: triangle list through a generated index buffer (quad i = v2i v2i+1 v2i+3 v2i+2)
    bool fan;              // TRIANGLE_FAN and POLYGON: topo is TRIANGLE_FAN (needs triangleFans where VK_KHR_portability_subset applies)
    bool line_loop;        // LINE_LOOP: topo is LINE_STRIP, the caller must close the loop (extra index / vertex)
};
// NVNdrawPrimitive: POINTS 0, LINES 1, LINE_LOOP 2, LINE_STRIP 3, TRIANGLES 4, TRIANGLE_STRIP 5, TRIANGLE_FAN 6, QUADS 7,
// QUAD_STRIP 8, POLYGON 9, LINES_ADJACENCY 0xA, LINE_STRIP_ADJACENCY 0xB, TRIANGLES_ADJACENCY 0xC, TRIANGLE_STRIP_ADJACENCY 0xD, PATCHES 0xE.
// Adjacency topologies need the geometryShader feature and patches the tessellationShader feature (not checked here).
Topology topology(u32 nvn_draw_primitive);

}  // namespace nvk

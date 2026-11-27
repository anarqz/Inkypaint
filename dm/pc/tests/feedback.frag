// SPDX-License-Identifier: GPL-3.0-or-later
#version 450
layout(set = 0, binding = 0) uniform sampler2D color;
layout(location = 0) out vec4 result;

void main() {
    vec4 previous = texelFetch(color, ivec2(160, 120), 0);
    result = vec4(1.0 - previous.rgb, previous.a);
}

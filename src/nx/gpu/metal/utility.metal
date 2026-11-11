/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#include <metal_stdlib>
using namespace metal;
struct Layout {
    uint width, height, depth, pitch, bh, bd, linear, to_block, switch2, y0, rows, z0, bias;
};
kernel void layout_copy(device const uchar* src [[buffer(0)]], device uchar* dst [[buffer(1)]],
                        constant Layout& p [[buffer(2)]], uint3 id [[thread_position_in_grid]]) {
    uint x = id.x, y = id.y + p.y0, z = id.z + p.z0;
    if (x >= p.width || id.y >= p.rows || id.z >= p.depth) return;
    uint gx = (p.width + 63) >> 6;
    uint block_rows = (p.height + (8u << p.bh) - 1) >> (3 + p.bh);
    uint block_size = 512u << (p.bh + p.bd);
    uint gob = ((z & ((1u << p.bd) - 1)) << p.bh) | ((y >> 3) & ((1u << p.bh) - 1));
    uint inside = ((x & 32) << 3) | ((x & 16) << 1) | (x & 15) | ((y & 6) << 5) | ((y & 1) << 4);
    if (p.switch2) inside ^= (((inside >> 5) ^ (inside >> 6)) & 1) * 96;
    uint bl = (z >> p.bd) * block_rows * gx * block_size + (y >> (3 + p.bh)) * gx * block_size + (x >> 6) * block_size +
              gob * 512 + inside;
    uint lin = (id.z * p.rows + id.y) * p.pitch + x;
    bl -= p.bias;
    if (p.linear) bl = (id.z * p.rows + id.y) * p.linear + x;
    if (p.to_block)
        dst[bl] = src[lin];
    else
        dst[lin] = src[bl];
}
struct Quad {
    float2 pos;
    float2 uv;
    float4 color;
};
struct Varying {
    float4 pos [[position]];
    float2 uv;
    float4 color;
};
vertex Varying ui_vertex(device const Quad* q [[buffer(0)]], constant float2& extent [[buffer(1)]],
                         uint i [[vertex_id]]) {
    return {float4(q[i].pos / extent * float2(2, -2) + float2(-1, 1), 0, 1), q[i].uv, q[i].color};
}
fragment float4 ui_fragment(Varying v [[stage_in]], texture2d<float> image [[texture(0)]], sampler smp [[sampler(0)]]) {
    return image.sample(smp, v.uv) * v.color;
}
struct Present {
    float4 uv;
    uint transform;
};
vertex Varying screen_vertex(uint i [[vertex_id]], constant Present& p [[buffer(0)]]) {
    float2 t = float2((i << 1) & 2, i & 2);
    float2 uv = t;
    if (p.transform & 4) uv = float2(uv.y, 1 - uv.x);
    if (p.transform & 1) uv.x = 1 - uv.x;
    if (p.transform & 2) uv.y = 1 - uv.y;
    return {float4(t * float2(2, -2) + float2(-1, 1), 0, 1), p.uv.xy + uv * p.uv.zw,
            float4((p.transform & 512) ? 1 : 0, (p.transform & 256) ? 1 : 0, 0, 0)};
}
fragment float4 screen_fragment(Varying v [[stage_in]], texture2d<float> image [[texture(0)]]) {
    constexpr sampler s(coord::normalized, address::clamp_to_edge, filter::linear);
    float4 color = image.sample(s, v.uv);
    if (v.color.x > 0.5)
        color.rgb = select(1.055 * pow(max(color.rgb, float3(0)), float3(1.0 / 2.4)) - 0.055, 12.92 * color.rgb,
                           color.rgb <= float3(0.0031308));
    if (v.color.y > 0.5) color.a = 1;
    return color;
}

struct CopySide {
    uint bl, pitch, wb, h, z, bh, bd, ox, oy;
};
struct CopyParams {
    CopySide src, dst;
    uint line, lines, cs, ns, nd, remap, fill, sel[4], a, b, switch2;
};
uint copy_offset(constant CopySide& s, uint x, uint y, uint switch2) {
    if (!s.bl) return y * s.pitch + x;
    x += s.ox;
    y += s.oy;
    uint gx = (s.wb + 63) >> 6, rows = (s.h + (8u << s.bh) - 1) >> (3 + s.bh), size = 512u << (s.bh + s.bd);
    uint gob = ((s.z & ((1u << s.bd) - 1)) << s.bh) | ((y >> 3) & ((1u << s.bh) - 1));
    uint inside = ((x & 32) << 3) | ((x & 16) << 1) | (x & 15) | ((y & 6) << 5) | ((y & 1) << 4);
    if (switch2) inside ^= (((inside >> 5) ^ (inside >> 6)) & 1) * 96;
    return (s.z >> s.bd) * rows * gx * size + (y >> (3 + s.bh)) * gx * size + (x >> 6) * size + gob * 512 + inside;
}
kernel void dma_copy(device const uchar* src [[buffer(0)]], device uchar* dst [[buffer(1)]],
                     constant CopyParams& p [[buffer(2)]], uint2 i [[thread_position_in_grid]]) {
    if (i.x >= p.line || i.y >= p.lines || (p.dst.bl && p.dst.oy + i.y >= p.dst.h)) return;
    uint target = copy_offset(p.dst, i.x, i.y, p.switch2), from = i.x;
    if (p.remap) {
        uint pixel = i.x / (p.cs * p.nd), component = (i.x / p.cs) % p.nd, byte = i.x % p.cs, sel = p.sel[component];
        if (sel >= 6) return;
        if (sel >= 4) {
            dst[target] = uchar((sel == 4 ? p.a : p.b) >> (byte * 8));
            return;
        }
        if (p.fill || sel >= p.ns) {
            dst[target] = 0;
            return;
        }
        from = (pixel * p.ns + sel) * p.cs + byte;
    }
    dst[target] = (p.src.bl && p.src.oy + i.y >= p.src.h) ? 0 : src[copy_offset(p.src, from, i.y, p.switch2)];
}

struct DepthParams {
    uint width, height, packed_pitch, depth_pitch, stencil_pitch, mode, pack;
};
kernel void depth_planes(device uchar* packed [[buffer(0)]], device float* depths [[buffer(1)]],
                         device uchar* stencil [[buffer(2)]], constant DepthParams& p [[buffer(3)]],
                         uint2 i [[thread_position_in_grid]]) {
    if (i.x >= p.width || i.y >= p.height) return;
    uint a = i.y * p.packed_pitch + i.x * (p.mode == 0x19 ? 8 : 4), d = i.y * (p.depth_pitch / 4) + i.x,
         s = i.y * p.stencil_pitch + i.x;
    device uint* word = (device uint*)(packed + a);
    if (!p.pack) {
        uint v = *word;
        if (p.mode == 0x19) {
            depths[d] = as_type<float>(v);
            stencil[s] = packed[a + 4];
        } else {
            uint z = p.mode == 0x14 ? v >> 8 : v & 0xffffff;
            depths[d] = float(z) / 16777215.0;
            stencil[s] = p.mode == 0x14 ? uchar(v) : p.mode == 0x15 ? 0 : uchar(v >> 24);
        }
    } else {
        if (p.mode == 0x19) {
            *word = as_type<uint>(depths[d]);
            word[1] = uint(stencil[s]);
        } else {
            uint z = uint(clamp(depths[d], 0.0, 1.0) * 16777215.0 + 0.5), v = uint(stencil[s]);
            *word = p.mode == 0x14 ? (z << 8) | v : p.mode == 0x15 ? z : z | (v << 24);
        }
    }
}

struct ClearParams {
    float4 color;
    float depth;
};
vertex float4 clear_vertex(uint i [[vertex_id]], constant ClearParams& p [[buffer(0)]]) {
    float2 t = float2((i << 1) & 2, i & 2);
    return float4(t * float2(2, -2) + float2(-1, 1), p.depth, 1);
}
fragment float4 clear_float(constant ClearParams& p [[buffer(0)]]) { return p.color; }
fragment uint4 clear_uint(constant ClearParams& p [[buffer(0)]]) { return as_type<uint4>(p.color); }
fragment int4 clear_sint(constant ClearParams& p [[buffer(0)]]) { return as_type<int4>(p.color); }

/* Metal has no 8-bit index fetch; expand on the GPU and normalize guest restart values. */
kernel void index_convert(device const uchar* src [[buffer(0)]], device uint* dst [[buffer(1)]],
                          constant uint4& p [[buffer(2)]], uint i [[thread_position_in_grid]]) {
    if (i >= p.x) return;
    uint v = 0;
    for (uint b = 0; b < p.y; b++) v |= uint(src[i * p.y + b]) << (8 * b);
    dst[i] = (p.z && v == p.w) ? 0xffffffffu : v;
}

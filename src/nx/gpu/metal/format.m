/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#import "nx/gpu/metal/metal.h"

static MtFormat fmt(MTLPixelFormat p, u32 bytes, u32 kind) {
    return (MtFormat){p, bytes, 1, 1, kind != 0, kind == 2, 0, 0};
}
MtFormat mt_color_format(u32 key) {
#define F(k, p, n, kind)                                                                                               \
    case k: return fmt(MTLPixelFormat##p, n, kind)
    switch (key) {
        case 0xc3: F(0xc0, RGBA32Float, 16, 0);
        case 0xc4: F(0xc1, RGBA32Sint, 16, 2);
        case 0xc5:
            F(0xc2, RGBA32Uint, 16, 1);
            F(0xc6, RGBA16Unorm, 8, 0);
            F(0xc7, RGBA16Snorm, 8, 0);
            F(0xc8, RGBA16Sint, 8, 2);
            F(0xc9, RGBA16Uint, 8, 1);
        case 0xce:
            F(0xca, RGBA16Float, 8, 0);
            F(0xcb, RG32Float, 8, 0);
            F(0xcc, RG32Sint, 8, 2);
            F(0xcd, RG32Uint, 8, 1);
        case 0xe6: F(0xcf, BGRA8Unorm, 4, 0);
        case 0xe7:
            F(0xd0, BGRA8Unorm_sRGB, 4, 0);
            F(0xd1, RGB10A2Unorm, 4, 0);
            F(0xd2, RGB10A2Uint, 4, 1);
        case 0xf9: F(0xd5, RGBA8Unorm, 4, 0);
        case 0xfa:
            F(0xd6, RGBA8Unorm_sRGB, 4, 0);
            F(0xd7, RGBA8Snorm, 4, 0);
            F(0xd8, RGBA8Sint, 4, 2);
            F(0xd9, RGBA8Uint, 4, 1);
            F(0xda, RG16Unorm, 4, 0);
            F(0xdb, RG16Snorm, 4, 0);
            F(0xdc, RG16Sint, 4, 2);
            F(0xdd, RG16Uint, 4, 1);
            F(0xde, RG16Float, 4, 0);
            F(0xdf, BGR10A2Unorm, 4, 0);
            F(0xe0, RG11B10Float, 4, 0);
            F(0xe3, R32Sint, 4, 2);
            F(0xe4, R32Uint, 4, 1);
            F(0xe5, R32Float, 4, 0);
            F(0xea, RG8Unorm, 2, 0);
            F(0xeb, RG8Snorm, 2, 0);
            F(0xec, RG8Sint, 2, 2);
            F(0xed, RG8Uint, 2, 1);
            F(0xee, R16Unorm, 2, 0);
            F(0xef, R16Snorm, 2, 0);
            F(0xf0, R16Sint, 2, 2);
            F(0xf1, R16Uint, 2, 1);
            F(0xf2, R16Float, 2, 0);
            F(0xf3, R8Unorm, 1, 0);
            F(0xf4, R8Snorm, 1, 0);
            F(0xf5, R8Sint, 1, 2);
            F(0xf6, R8Uint, 1, 1);
        default: return (MtFormat){0};
    }
#undef F
}
MtFormat mt_depth_format(u32 key) {
    MtFormat f = {0};
    if (key == 0x0a) f = fmt(MTLPixelFormatDepth32Float, 4, 0);
    if (key == 0x13) f = fmt(MTLPixelFormatDepth16Unorm, 2, 0);
    if (key >= 0x14 && key <= 0x19) {
        f = fmt(MTLPixelFormatDepth32Float_Stencil8, key == 0x19 ? 8 : 4, 0);
        f.stencil = 1;
    }
    f.depth = 1;
    return f;
}
MtFormat mt_texture_format(u32 word, int srgb) {
    u32 key = word & 0x7f, ty = word >> 7 & 7;
#define PICK(p, n)                                                                                                     \
    return fmt(ty == 7   ? MTLPixelFormat##p##Float                                                                    \
               : ty == 1 ? MTLPixelFormat##p##Snorm                                                                    \
               : ty == 4 ? MTLPixelFormat##p##Uint                                                                     \
               : ty == 3 ? MTLPixelFormat##p##Sint                                                                     \
                         : MTLPixelFormat##p##Unorm,                                                                   \
               n,                                                                                                      \
               ty == 4   ? 1                                                                                           \
               : ty == 3 ? 2                                                                                           \
                         : 0)
#define INT(p, n)                                                                                                      \
    return fmt(ty == 7   ? MTLPixelFormat##p##Float                                                                    \
               : ty == 4 ? MTLPixelFormat##p##Uint                                                                     \
                         : MTLPixelFormat##p##Sint,                                                                    \
               n,                                                                                                      \
               ty == 7   ? 0                                                                                           \
               : ty == 4 ? 1                                                                                           \
                         : 2)
#define BLOCK(k, p, n)                                                                                                 \
    case k: return (MtFormat){srgb ? MTLPixelFormat##p##_sRGB : MTLPixelFormat##p, n, 4, 4, 0, 0, 0, 0}
    switch (key) {
        case 1: INT(RGBA32, 16);
        case 3: PICK(RGBA16, 8);
        case 4: INT(RG32, 8);
        case 7:
        case 8:
            if (ty != 1 && ty != 3 && ty != 4)
                return fmt(srgb ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm, 4, 0);
            return fmt(ty == 1   ? MTLPixelFormatRGBA8Snorm
                       : ty == 3 ? MTLPixelFormatRGBA8Sint
                                 : MTLPixelFormatRGBA8Uint,
                       4,
                       ty == 1   ? 0
                       : ty == 3 ? 2
                                 : 1);
        case 9: return fmt(ty == 4 ? MTLPixelFormatRGB10A2Uint : MTLPixelFormatRGB10A2Unorm, 4, ty == 4);
        case 0xc: PICK(RG16, 4);
        case 0xf: INT(R32, 4);
        case 0x18:
            return fmt(ty == 1   ? MTLPixelFormatRG8Snorm
                       : ty == 3 ? MTLPixelFormatRG8Sint
                       : ty == 4 ? MTLPixelFormatRG8Uint
                                 : MTLPixelFormatRG8Unorm,
                       2,
                       ty == 4   ? 1
                       : ty == 3 ? 2
                                 : 0);
        case 0x1b: PICK(R16, 2);
        case 0x1c:
        case 0x1d:
            return fmt(ty == 1   ? MTLPixelFormatR8Snorm
                       : ty == 3 ? MTLPixelFormatR8Sint
                       : ty == 4 ? MTLPixelFormatR8Uint
                                 : MTLPixelFormatR8Unorm,
                       1,
                       ty == 4   ? 1
                       : ty == 3 ? 2
                                 : 0);
        case 0x20: return fmt(MTLPixelFormatRGB9E5Float, 4, 0);
        case 0x21:
            return fmt(MTLPixelFormatRG11B10Float, 4, 0);
            BLOCK(0x24, BC1_RGBA, 8);
            BLOCK(0x25, BC2_RGBA, 16);
            BLOCK(0x26, BC3_RGBA, 16);
        case 0x27:
            return (MtFormat){ty == 1 ? MTLPixelFormatBC4_RSnorm : MTLPixelFormatBC4_RUnorm, 8, 4, 4, 0, 0, 0, 0};
        case 0x28:
            return (MtFormat){ty == 1 ? MTLPixelFormatBC5_RGSnorm : MTLPixelFormatBC5_RGUnorm, 16, 4, 4, 0, 0, 0, 0};
            BLOCK(0x17, BC7_RGBAUnorm, 16);
        case 0x10:
        case 0x11:
            return (MtFormat){
                key == 0x10 ? MTLPixelFormatBC6H_RGBFloat : MTLPixelFormatBC6H_RGBUfloat, 16, 4, 4, 0, 0, 0, 0};
        case 0x0d:
        case 0x0e:
        case 0x29:
        case 0x2a:
        case 0x2b: return mt_depth_format(0x14);
        case 0x30: return mt_depth_format(0x19);
        case 0x2f: return mt_depth_format(0x0a);
        case 0x3a: return mt_depth_format(0x13);
#define ASTC(k, w, h)                                                                                                  \
    case k:                                                                                                            \
        return (MtFormat){                                                                                             \
            srgb ? MTLPixelFormatASTC_##w##x##h##_sRGB : MTLPixelFormatASTC_##w##x##h##_LDR, 16, w, h, 0, 0, 0, 0}
            ASTC(0x40, 4, 4);
            ASTC(0x50, 5, 4);
            ASTC(0x41, 5, 5);
            ASTC(0x51, 6, 5);
            ASTC(0x42, 6, 6);
            ASTC(0x55, 8, 5);
            ASTC(0x52, 8, 6);
            ASTC(0x44, 8, 8);
            ASTC(0x56, 10, 5);
            ASTC(0x57, 10, 6);
            ASTC(0x53, 10, 8);
            ASTC(0x45, 10, 10);
            ASTC(0x54, 12, 10);
            ASTC(0x46, 12, 12);
        default: return (MtFormat){0};
    }
#undef ASTC
#undef BLOCK
#undef PICK
#undef INT
}
MTLVertexFormat mt_vertex_format(u32 size, u32 type, int bgra) {
    if (bgra && size == 0x0a && (type == 2 || type == 7)) return MTLVertexFormatUChar4Normalized_BGRA;
    /* Metal fetch converts normalized and scaled integer attributes to float for float shader inputs. */
#define V(n)                                                                                                           \
    (type == 1                ? MTLVertexFormatChar##n##Normalized                                                     \
     : type == 2 || type == 7 ? MTLVertexFormatUChar##n##Normalized                                                    \
     : type == 3 || type == 6 ? MTLVertexFormatChar##n                                                                 \
                              : MTLVertexFormatUChar##n)
#define H(n)                                                                                                           \
    (type == 7                ? MTLVertexFormatHalf##n                                                                 \
     : type == 1              ? MTLVertexFormatShort##n##Normalized                                                    \
     : type == 2              ? MTLVertexFormatUShort##n##Normalized                                                   \
     : type == 3 || type == 6 ? MTLVertexFormatShort##n                                                                \
                              : MTLVertexFormatUShort##n)
#define W(n) (type == 7 ? MTLVertexFormatFloat##n : type == 3 ? MTLVertexFormatInt##n : MTLVertexFormatUInt##n)
    switch (size) {
        case 0x01: return W(4);
        case 0x02: return W(3);
        case 0x04: return W(2);
        case 0x12: return type == 7 ? MTLVertexFormatFloat : type == 3 ? MTLVertexFormatInt : MTLVertexFormatUInt;
        case 0x03: return H(4);
        case 0x05: return H(3);
        case 0x0f: return H(2);
        case 0x1b:
            return type == 7                ? MTLVertexFormatHalf
                   : type == 1              ? MTLVertexFormatShortNormalized
                   : type == 2              ? MTLVertexFormatUShortNormalized
                   : type == 3 || type == 6 ? MTLVertexFormatShort
                                            : MTLVertexFormatUShort;
        case 0x0a: return V(4);
        case 0x13: return V(3);
        case 0x18: return V(2);
        case 0x1d:
            return type == 1                ? MTLVertexFormatCharNormalized
                   : type == 2 || type == 7 ? MTLVertexFormatUCharNormalized
                   : type == 3 || type == 6 ? MTLVertexFormatChar
                                            : MTLVertexFormatUChar;
        case 0x30: return type == 1 ? MTLVertexFormatInt1010102Normalized : MTLVertexFormatUInt1010102Normalized;
        case 0x31:
            if (@available(macOS 14.0, *)) return MTLVertexFormatFloatRG11B10;
            return MTLVertexFormatInvalid;
        default: return MTLVertexFormatInvalid;
    }
#undef V
#undef H
#undef W
}

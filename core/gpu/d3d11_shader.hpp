#pragma once

/// The shader of d3d11_drawer.cpp. Does for one pixel what PixelWriter does, with the same integers.
/// rXX stands for the last payload of the GE command XX. Video memory is an array of 16-bit words.
///
/// For sharper pictures there are scale * scale copies of video memory. Each has the pixels as seen
/// from another place inside of them. What programs write goes into all copies.
namespace anypsp::gpu {

/// Colors with all their bits, next to the 16-bit ones that programs see. Those are dithered, with a
/// pattern that many games change for every picture because the PSP's slow screen mixes them. An entry
/// counts only while it still fits its word, so nobody has to delete it when something else changes that.
inline constexpr char kSmoothColors[] = R"(
uint expand5(uint v) { v &= 31u; return (v << 3) | (v >> 2); }
uint expand6(uint v) { v &= 63u; return (v << 2) | (v >> 4); }

uint expand_color(uint format, uint raw) {
    if (format == 0u) return (expand5(raw >> 11) << 16) | (expand6(raw >> 5) << 8) | expand5(raw);
    if (format == 1u) {
        return ((raw & 0x8000u) ? 0xFF000000u : 0u) | (expand5(raw >> 10) << 16) | (expand5(raw >> 5) << 8) | expand5(raw);
    }
    return ((raw & 15u) | ((raw & 0xF0u) << 4) | ((raw & 0xF00u) << 8) | ((raw & 0xF000u) << 12)) * 17u;
}

uint sign_of(uint raw) { return ((raw ^ (raw >> 8)) + 1u) & 255u; }

uint smooth_color(uint entry, uint plain, uint raw) {
    if ((entry >> 24) != sign_of(raw)) return plain;
    for (uint sh = 0; sh < 24u; sh += 8u) {
        if (abs((int)((entry >> sh) & 255u) - (int)((plain >> sh) & 255u)) > 25) return plain;
    }
    return (entry & 0x00FFFFFFu) | (plain & 0xFF000000u);
}
)";

inline constexpr char kShapeShader[] = R"(
struct Shape {
    uint kind, state;
    int x0, y0, x1, y1;
    uint flags; // 1: fog or highlights, 2: mip level for each pixel
    int level;
    float inv_area;
    float g[6];
    float v[42]; // three times: color, u, v, q, z, highlight, fog, x, y
};
struct State {
    uint color_base, color_stride, format;
    uint depth_on, depth_base, depth_stride, depth_width;
    uint through, blend, z_test, textured, mip_count, write_protect;
    float depth_min, depth_max;
    uint mip_at[8], mip_width[8], mip_height[8];
    float mip_columns[8], mip_rows[8];
    uint r[REGISTERS];
};
cbuffer Batch : register(b0) { uint first_shape; float view_width, view_height; uint scale; };
StructuredBuffer<Shape> shapes : register(t0);
StructuredBuffer<State> states : register(t1);
Buffer<uint> texels : register(t2);
RasterizerOrderedBuffer<uint> vram : register(u0);
#ifdef SMOOTH
RasterizerOrderedBuffer<uint> full_colors : register(u1);
#endif

static uint g_copy = 0u; // start of the copy that the pixel belongs to
static uint2 g_dither = uint2(0u, 0u); // place in the dither pattern

struct Corner { float4 pos : SV_Position; nointerpolation uint shape : SHAPE; };

Corner vs_main(uint id : SV_VertexID, uint instance : SV_InstanceID) {
    Corner o;
    o.shape = first_shape + instance;
    Shape h = shapes[o.shape];
    bool right = id == 1 || id == 2 || id == 4, low = id == 2 || id == 4 || id == 5;
    float2 p = float2(right ? h.x1 + 1 : h.x0, low ? h.y1 + 1 : h.y0);
    o.pos = float4(p.x / view_width * 2.0 - 1.0, 1.0 - p.y / view_height * 2.0, 0.5, 1.0);
    return o;
}

uint channel(uint c, uint shift) { return (c >> shift) & 255u; }
uint clamp_u8(float v) { return (uint)clamp(v + 0.01, 0.0, 255.0); }
uint mul_channel(uint a, uint b) { return (2u * a + 1u) * (2u * b + 1u) / 1024u; }
bool finite(float v) { return (asuint(v) & 0x7F800000u) != 0x7F800000u; }

bool compare(uint func, uint a, uint b) {
    switch (func & 7u) {
    case 0: return false;
    case 1: return true;
    case 2: return a == b;
    case 3: return a != b;
    case 4: return a < b;
    case 5: return a <= b;
    case 6: return a > b;
    default: return a >= b;
    }
}

float ge_log2(float v) {
    uint bits = asuint(v);
    return (float)((int)(bits >> 23) - 127) + (asfloat((bits & 0x7FFFFFu) | 0x3F800000u) - 1.0);
}

int mip_level(State s, float step) {
    int bias = (int)(s.rC8 << 8) >> 24;
    float level = 0.0;
    if ((s.rC8 & 3u) == 0u) level = ge_log2(clamp(step, 1.0e-6, 1.0e6));
    else if ((s.rC8 & 3u) == 2u) level = 1.0 + ge_log2(clamp(abs(asfloat(s.rD0 << 8)), 1.0e-6, 1.0e6));
    return (int)floor(level * 16.0) + bias;
}

uint wrap(int i, uint size, bool hold) { return hold ? (uint)clamp(i, 0, (int)size - 1) : (uint)i & (size - 1u); }

uint sample_mip(State s, uint level, float u, float v, bool blur) {
    uint at = s.mip_at[level], width = s.mip_width[level], height = s.mip_height[level];
    bool hold_u = (s.rC7 & 1u) != 0u, hold_v = (s.rC7 & 0x100u) != 0u;
    precise float tu = clamp((finite(u) ? u : 0.0) * s.mip_columns[level], -1.0e6, 1.0e6);
    precise float tv = clamp((finite(v) ? v : 0.0) * s.mip_rows[level], -1.0e6, 1.0e6);
    if (!blur) return texels[at + wrap((int)floor(tv), height, hold_v) * width + wrap((int)floor(tu), width, hold_u)];
    tu -= 0.5;
    tv -= 0.5;
    int x = (int)floor(tu), y = (int)floor(tv);
    uint fx = (uint)((tu - (float)x) * 16.0), fy = (uint)((tv - (float)y) * 16.0);
    uint upper = at + wrap(y, height, hold_v) * width, lower = at + wrap(y + 1, height, hold_v) * width;
    uint left = wrap(x, width, hold_u), right = wrap(x + 1, width, hold_u);
    uint a = texels[upper + left], b = texels[upper + right], c = texels[lower + left], d = texels[lower + right];
    uint wa = (16u - fx) * (16u - fy), wb = fx * (16u - fy), wc = (16u - fx) * fy, wd = fx * fy;
    const uint kEven = 0x00FF00FFu;
    uint even = (a & kEven) * wa + (b & kEven) * wb + (c & kEven) * wc + (d & kEven) * wd;
    uint odd = ((a >> 8) & kEven) * wa + ((b >> 8) & kEven) * wb + ((c >> 8) & kEven) * wc + ((d >> 8) & kEven) * wd;
    return ((even >> 8) & kEven) | (odd & ~kEven);
}

uint texture_color(State s, float u, float v, int level) {
    uint filter = s.rC6 & 7u, first = 0u, second = 0u, part = 0u;
    bool blur = (filter & 1u) != 0u;
    if (level <= 0) {
        blur = (s.rC6 & 0x100u) != 0u;
    } else if ((filter & 4u) != 0u) {
        uint last = s.mip_count - 1u;
        if ((filter & 2u) == 0u) {
            first = min(((uint)level + 8u) >> 4, last);
        } else {
            first = min((uint)level >> 4, last);
            second = ((uint)level >> 4) + 1u;
            if (second <= last) part = (uint)level & 15u;
        }
    }
    uint a = sample_mip(s, first, u, v, blur);
    [branch] if (part == 0u) return a;
    uint b = sample_mip(s, second, u, v, blur), rgba = 0u;
    for (uint sh = 0; sh < 32u; sh += 8u) rgba |= ((channel(a, sh) * (16u - part) + channel(b, sh) * part) / 16u) << sh;
    return rgba;
}

uint load_color(uint format, uint at) {
    at += g_copy;
    uint raw = vram[at];
    if (format == 3u) return raw | (vram[at + 1u] << 16);
    uint plain = expand_color(format, raw);
#ifdef SMOOTH
    return smooth_color(full_colors[at], plain, raw);
#else
    return plain;
#endif
}

/// `smooth` is the color before dithering.
void store_color(uint format, uint at, uint c, uint smooth) {
    uint r = channel(c, 0), g = channel(c, 8), b = channel(c, 16), a = channel(c, 24), raw = c & 0xFFFFu;
    if (format == 0u) raw = (r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11);
    else if (format == 1u) raw = (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a >> 7) << 15);
    else if (format == 2u) raw = (r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | ((a >> 4) << 12);
    at += g_copy;
    vram[at] = raw;
    if (format == 3u) vram[at + 1u] = c >> 16;
#ifdef SMOOTH
    else full_colors[at] = (smooth & 0x00FFFFFFu) | (sign_of(raw) << 24);
#endif
}

/// Where GuestMemory::vram_mirror_offset() finds a depth value.
uint depth_place(State s, uint x, uint y) {
    uint at = (s.depth_base + y * s.depth_stride + x * 2u) & 0x1FFFFFu, width = s.depth_width;
    if (width == 0u) {
        uint bits = at & 0x600u;
        return (bits == 0u || bits == 0x600u ? at ^ 0x600u : at) >> 1;
    }
    uint columns = width - 0x20u, top = width / 2u, inside = at & columns;
    at = (at & ~columns) | ((inside & (top - 0x20u)) << 1) | ((inside & top) ? 0x20u : 0u);
    return (at ^ (width * 8u + 0x40u)) >> 1;
}

uint dithered(State s, uint c) {
    uint2 at = g_dither;
    if ((s.r20 & 1u) == 0u) return c;
    uint4 rows = uint4(s.rE2, s.rE3, s.rE4, s.rE5);
    int entry = (int)((rows[at.y & 3u] >> ((at.x & 3u) * 4u)) & 15u), change = entry - (entry & 8) * 2;
    uint result = c & 0xFF000000u;
    for (uint sh = 0; sh < 24u; sh += 8u) result |= (uint)clamp((int)channel(c, sh) + change, 0, 255) << sh;
    return result;
}

uint blend_factor(uint kind, uint other, uint fixed_color, uint sa, uint da) {
    switch (kind) {
    case 0: return other;
    case 1: return 255u - other;
    case 2: return sa;
    case 3: return 255u - sa;
    case 4: return da;
    case 5: return 255u - da;
    case 6: return 2u * sa;
    case 7: return 255u - min(255u, 2u * sa);
    case 8: return 2u * da;
    case 9: return 255u - min(255u, 2u * da);
    default: return fixed_color;
    }
}

uint stencil_op(State s, uint shift, uint stencil) {
    uint step = s.format == 1u ? 128u : (s.format == 2u ? 16u : 1u);
    switch ((s.rDD >> shift) & 7u) {
    case 1: return 0u;
    case 2: return channel(s.rDC, 8);
    case 3: return stencil ^ 255u;
    case 4: return min(255u, stencil + step);
    case 5: return stencil - min(stencil, step);
    default: return stencil;
    }
}

uint blended(State s, uint src, uint dst) {
    uint mode = s.rDF, sa = channel(src, 24), da = channel(dst, 24), result = src & 0xFF000000u;
    for (uint sh = 0; sh < 24u; sh += 8u) {
        uint from = channel(src, sh), d = channel(dst, sh);
        int a = (int)mul_channel(from, blend_factor(mode & 15u, d, channel(s.rE0, sh), sa, da));
        int b = (int)mul_channel(d, blend_factor((mode >> 4) & 15u, from, channel(s.rE1, sh), sa, da));
        int c = a + b;
        switch ((mode >> 8) & 7u) {
        case 1: c = a - b; break;
        case 2: c = b - a; break;
        case 3: c = (int)min(from, d); break;
        case 4: c = (int)max(from, d); break;
        case 5: c = abs((int)from - (int)d); break;
        default: break;
        }
        result |= (uint)clamp(c, 0, 255) << sh;
    }
    return result;
}

uint logic(uint op, uint a, uint d) {
    switch (op & 15u) {
    case 0: return 0u;
    case 1: return a & d;
    case 2: return a & ~d;
    case 3: return a;
    case 4: return ~a & d;
    case 5: return d;
    case 6: return a ^ d;
    case 7: return a | d;
    case 8: return ~(a | d);
    case 9: return ~(a ^ d);
    case 10: return ~d;
    case 11: return a | ~d;
    case 12: return ~a;
    case 13: return ~a | d;
    case 14: return ~(a & d);
    default: return 0xFFFFFFFFu;
    }
}

void write_pixel(State s, uint2 at, float z, uint src) {
    uint place = (s.color_base + at.y * s.color_stride + at.x * (s.format == 3u ? 4u : 2u)) >> 1;
    uint z_place = g_copy + depth_place(s, at.x, at.y), own_z = (uint)clamp(z, 0.0, 65535.0);
    if (s.rD3 & 1u) { // clear mode
        uint keep = s.write_protect | ((s.rD3 & 0x100u) ? 0u : 0x00FFFFFFu) | ((s.rD3 & 0x200u) ? 0u : 0xFF000000u);
        uint before = load_color(s.format, place);
        store_color(s.format, place, (before & keep) | (dithered(s, src) & ~keep), (before & keep) | (src & ~keep));
        if (s.depth_on && (s.rD3 & 0x400u)) vram[z_place] = own_z;
        return;
    }
    if (!s.through) {
        if (s.r1C & 1u) z = clamp(z, 0.0, 65535.0);
        if (z < s.depth_min || z > s.depth_max) return;
    }
    if (s.r27 & 1u) {
        uint mask = s.rDA & 0xFFFFFFu, func = s.rD8 & 3u;
        bool equal = (src & mask) == (s.rD9 & mask);
        if (func == 0u || (func == 2u && !equal) || (func == 3u && equal)) return;
    }
    if (s.r22 & 1u) {
        uint mask = channel(s.rDB, 16);
        if (!compare(s.rDB, channel(src, 24) & mask, channel(s.rDB, 8) & mask)) return;
    }
    uint dst = load_color(s.format, place), stencil = channel(dst, 24);
    bool stencil_test = (s.r24 & 1u) != 0u, passed = true;
    if (stencil_test) {
        uint mask = channel(s.rDC, 16);
        if (!compare(s.rDC, channel(s.rDC, 8) & mask, stencil & mask)) {
            passed = false;
            stencil = stencil_op(s, 0, stencil);
        }
    }
    if (passed && s.z_test && s.depth_on) {
        if (!compare(s.rDE, own_z, vram[z_place])) {
            if (!stencil_test) return;
            passed = false;
            stencil = stencil_op(s, 8, stencil);
        } else if ((s.rE7 & 1u) == 0u) {
            vram[z_place] = own_z;
        }
    }
    uint result = dst, smooth = dst;
    if (passed) {
        if (stencil_test) stencil = stencil_op(s, 16, stencil);
        result = s.blend ? blended(s, src, dst) : src;
        smooth = result;
        result = dithered(s, result);
        if (s.r28 & 1u) smooth = result = logic(s.rE6, result, dst);
    }
    result = (result & 0x00FFFFFFu) | (stencil << 24);
    store_color(s.format, place, (dst & s.write_protect) | (result & ~s.write_protect),
                (dst & s.write_protect) | (smooth & ~s.write_protect));
}

bool outside(float w, float2 p, float2 q) {
    bool owned = p.y > q.y ? false : (p.y == q.y ? p.x > q.x : true);
    return w < 0.0 || (w == 0.0 && !owned);
}

void ps_main(Corner i) {
    Shape h = shapes[i.shape];
    State s = states[h.state];
    uint2 spot = (uint2)i.pos.xy, at = spot / scale, inside = spot % scale;
    g_copy = (inside.y * scale + inside.x) * 0x100000u;
    g_dither = s.through ? at : spot;
    // Flat pictures stay as they are. Between their pixels they would mix with their neighbors in the texture.
    float2 p = s.through ? float2(at) + 0.5 : (float2(spot) + 0.5) / (float)scale;
    precise float f[12];
    uint k;
    [branch] if (h.kind == 2u) {
        float2 a = float2(h.v[12], h.v[13]), b = float2(h.v[26], h.v[27]), c = float2(h.v[40], h.v[41]);
        precise float e0 = (p.x - b.x) * (c.y - b.y) - (p.y - b.y) * (c.x - b.x);
        precise float e1 = (p.x - c.x) * (a.y - c.y) - (p.y - c.y) * (a.x - c.x);
        precise float e2 = (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x);
        if (outside(e0, b, c) || outside(e1, c, a) || outside(e2, a, b)) return;
        precise float wa = e0 * h.inv_area, wb = e1 * h.inv_area, wc = e2 * h.inv_area;
        for (k = 0; k < 12u; ++k) f[k] = h.v[k] * wa + h.v[14u + k] * wb + h.v[28u + k] * wc;
        f[7] = h.v[7] + (h.v[21] - h.v[7]) * wb + (h.v[35] - h.v[7]) * wc; // a flat shape keeps its depth
    } else if (h.kind == 3u) {
        float2 a = float2(h.v[12], h.v[13]), b = float2(h.v[26], h.v[27]);
        bool rotated = (a.x < b.x) != (a.y < b.y);
        precise float tx = (p.x - a.x) / (b.x - a.x), ty = (p.y - a.y) / (b.y - a.y);
        for (k = 0; k < 12u; ++k) f[k] = h.v[14u + k];
        f[4] = h.v[4] + (h.v[18] - h.v[4]) * (rotated ? ty : tx);
        f[5] = h.v[5] + (h.v[19] - h.v[5]) * (rotated ? tx : ty);
        f[6] = h.v[6] + (h.v[20] - h.v[6]) * tx;
    } else {
        for (k = 0; k < 12u; ++k) f[k] = h.v[k];
    }
    uint col = clamp_u8(f[0]) | (clamp_u8(f[1]) << 8) | (clamp_u8(f[2]) << 16) | (clamp_u8(f[3]) << 24);
    uint sh;
    [branch] if (s.textured && (s.rD3 & 1u) == 0u) {
        precise float inv_q = f[6] != 0.0 ? 1.0 / f[6] : 0.0;
        precise float u = f[4] * inv_q, v = f[5] * inv_q;
        int level = h.level;
        if (h.flags & 2u) {
            float columns = s.mip_columns[0], rows = s.mip_rows[0];
            precise float steps = max(max(abs(h.g[0] - u * h.g[2]) * columns, abs(h.g[1] - v * h.g[2]) * rows),
                                      max(abs(h.g[3] - u * h.g[5]) * columns, abs(h.g[4] - v * h.g[5]) * rows));
            level = mip_level(s, steps * abs(inv_q) / (s.through ? 1.0 : (float)scale));
        }
        uint texel;
        [branch] if (f[6] <= 0.0 && !s.through && (s.rC0 & 3u) == 1u) {
            texel = texels[s.mip_at[0] + s.mip_width[0] * s.mip_height[0] - 1u]; // behind the projector
        } else {
            texel = texture_color(s, u, v, level);
        }
        uint func = s.rC9 & 7u, scale = (s.rC9 & 0x10000u) ? 2u : 1u;
        bool use_alpha = (s.rC9 & 0x100u) != 0u;
        uint ta = channel(texel, 24), ca = channel(col, 24), alpha = use_alpha ? (ca + 1u) * ta / 256u : ca, rgb = 0u;
        for (sh = 0; sh < 24u; sh += 8u) {
            uint t = channel(texel, sh), c = channel(col, sh), env = channel(s.rCA, sh), value;
            if (func == 0u) value = (c + 1u) * t;
            else if (func == 1u) value = use_alpha ? c * (255u - ta) + t * ta + 255u : t * 256u;
            else if (func == 2u) value = c * (255u - t) + env * t + 255u;
            else if (func == 3u) value = t * 256u;
            else value = (c + t) * 256u;
            rgb |= min(255u, value * scale / 256u) << sh;
        }
        if (func == 1u) alpha = ca;
        else if (func == 3u) alpha = use_alpha ? ta : ca;
        col = rgb | (alpha << 24);
    }
    if (h.flags & 1u) {
        uint fog = (uint)clamp(f[11] * 256.0, 0.0, 255.0), rgb = 0u;
        for (k = 0; k < 3u; ++k) {
            uint c = min(255u, channel(col, k * 8u) + clamp_u8(f[8u + k]));
            if (s.r1F & 1u) c = (c * fog + channel(s.rCF, k * 8u) * (255u - fog) + 255u) / 256u;
            rgb |= c << (k * 8u);
        }
        col = rgb | (col & 0xFF000000u);
    }
    write_pixel(s, at, f[7], col);
}
)";

/// Copies what programs wrote into all copies of video memory, 64 bytes at a time.
inline constexpr char kUploadShader[] = R"(
struct Piece { uint start; uint words[16]; };
StructuredBuffer<Piece> pieces : register(t0);
RWBuffer<uint> vram : register(u0);
[numthreads(32, 1, 1)]
void cs_main(uint3 group : SV_GroupID, uint word : SV_GroupIndex) {
    uint two = pieces[group.x].words[word >> 1];
    vram[group.y * 0x100000u + pieces[group.x].start + word] = (word & 1u) ? two >> 16 : two & 0xFFFFu;
}
)";

/// Makes a texture of something that was drawn, from the copy that programs see.
inline constexpr char kTextureShader[] = R"(
cbuffer Copy : register(b0) { uint start, stride, format, width, height, columns, target, unused; };
Buffer<uint> vram : register(t0);
Buffer<uint> full_colors : register(t1);
RWBuffer<uint> texels : register(u0);
[numthreads(8, 8, 1)]
void cs_main(uint3 at : SV_DispatchThreadID) {
    if (at.x >= width || at.y >= height) return;
    uint c = 0u;
    if (at.x < columns) {
        uint place = start + at.y * stride + at.x * (format == 3u ? 2u : 1u), raw = vram[place];
        if (format == 3u) {
            c = raw | (vram[place + 1u] << 16);
        } else {
            c = expand_color(format, raw);
#ifdef SMOOTH
            c = smooth_color(full_colors[place], c, raw);
#endif
            if (format == 0u) c |= 0xFF000000u;
        }
    }
    texels[target + at.y * width + at.x] = c;
}
)";

/// Puts the copies of a picture together, for a file (cs_main) or for a window (vs_main, ps_main).
inline constexpr char kPictureShader[] = R"(
cbuffer Picture : register(b0) {
    uint start, stride, format, width, height, scale, from_pixels, unused;
    float left, top, across, down; // its place in the window
};
Buffer<uint> vram : register(t0);
Buffer<uint> full_colors : register(t1);
StructuredBuffer<uint> pixels : register(t2);
RWStructuredBuffer<uint> picture : register(u0);

uint color_at(uint2 spot) {
    if (from_pixels) return pixels[spot.y * width + spot.x];
    uint2 at = spot / scale, inside = spot % scale;
    uint place = (inside.y * scale + inside.x) * 0x100000u + start + at.y * stride + at.x * (format == 3u ? 2u : 1u);
    uint raw = vram[place];
    if (format == 3u) return raw | (vram[place + 1u] << 16);
#ifdef SMOOTH
    return smooth_color(full_colors[place], expand_color(format, raw), raw);
#else
    return expand_color(format, raw);
#endif
}

float4 vs_main(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1u ? 3.0 : -1.0, id == 2u ? -3.0 : 1.0, 0.5, 1.0);
}

float4 ps_main(float4 pos : SV_Position) : SV_Target {
    // Four looks for each pixel of the window, which mixes pixels of the picture at their borders.
    float2 size = float2(width, height) * (from_pixels ? 1.0 : (float)scale), step = size / float2(across, down);
    float2 middle = (pos.xy - float2(left, top)) * step;
    float3 sum = 0.0;
    for (uint i = 0; i < 4u; ++i) {
        float2 look = middle + step * (float2(i & 1u, i >> 1) * 0.5 - 0.25);
        uint c = color_at((uint2)clamp(look, 0.0, size - 1.0));
        sum += float3(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u);
    }
    return float4(sum / (4.0 * 255.0), 1.0);
}

[numthreads(8, 8, 1)]
void cs_main(uint3 spot : SV_DispatchThreadID) {
    if (spot.x >= width * scale || spot.y >= height * scale) return;
    picture[spot.y * width * scale + spot.x] = color_at(spot.xy) | 0xFF000000u;
}
)";

} // namespace anypsp::gpu

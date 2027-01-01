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
    uint flags; // 1: fog or highlights, 2: mip level for each pixel, 4: drawn from the right
    int level;
    float inv_area;
    float g[4];
    uint v[42]; // three times color, u, v, q, z, highlight, fog, x, y; or the planes of a triangle, see CardShape
    uint places[9]; // the planes of u, v and q, each with its base and its two slopes
    float unit[3];
    int rows_down, columns_back; // how far it lies from its place in memory
};
struct State {
    uint color_base, color_stride, format;
    uint depth_on, depth_base, depth_stride, depth_width;
    uint through, blend, z_test, textured, mip_count, write_protect;
    float depth_min, depth_max;
    uint mip_at[8], mip_width[8], mip_height[8], mip_times[8];
    float mip_columns[8], mip_rows[8];
    uint r[REGISTERS];
};
cbuffer Batch : register(b0) { uint first_shape; float view_width, view_height; uint scale; uint most_looks; uint3 unused; };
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
    float2 p = float2(right ? h.x1 + 1 : h.x0, low ? h.y1 + 1 : h.y0) + float2(-h.columns_back, h.rows_down);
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

int sixteenths(float v) { return (int)floor(ge_log2(clamp(abs(v), 1.0e-9, 1.0e9)) * 16.0); }

/// As mip_level() in pixel_pipeline.cpp. `finer` is how many places a pixel has in each direction.
int mip_level(State s, float gradient, float q, float finer) {
    int bias = (int)(s.rC8 << 8) >> 24;
    if ((s.rC8 & 3u) == 0u) return sixteenths(gradient / finer) - sixteenths(q) + bias;
    if ((s.rC8 & 3u) == 2u) return 16 + sixteenths(asfloat(s.rD0 << 8) / finer) - sixteenths(q) + bias;
    return bias;
}

uint wrap(int i, uint size, bool hold) { return hold ? (uint)clamp(i, 0, (int)size - 1) : (uint)i & (size - 1u); }

uint mix(uint a, uint b, uint part) {
    const uint kEven = 0x00FF00FFu;
    uint even = ((a & kEven) * (16u - part) + (b & kEven) * part) >> 4;
    uint odd = (((a >> 8) & kEven) * (16u - part) + ((b >> 8) & kEven) * part) << 4;
    return (even & kEven) | (odd & ~kEven);
}

uint sample_mip(State s, uint level, float u, float v, bool blur) {
    uint at = s.mip_at[level], width = s.mip_width[level], height = s.mip_height[level];
    bool hold_u = (s.rC7 & 1u) != 0u, hold_v = (s.rC7 & 0x100u) != 0u;
    // In sixteenths, rounded toward 0.
    precise float column = (finite(u) ? u : 0.0) * s.mip_columns[level] * (float)s.mip_times[level] * 16.0;
    precise float row = (finite(v) ? v : 0.0) * s.mip_rows[level] * (float)s.mip_times[level] * 16.0;
    int tu = (int)clamp(column, -1.0e7, 1.0e7), tv = (int)clamp(row, -1.0e7, 1.0e7);
    if (!blur) return texels[at + wrap(tv >> 4, height, hold_v) * width + wrap(tu >> 4, width, hold_u)];
    tu -= 8;
    tv -= 8;
    int x = tu >> 4, y = tv >> 4;
    uint fx = (uint)tu & 15u, fy = (uint)tv & 15u;
    uint upper = at + wrap(y, height, hold_v) * width, lower = at + wrap(y + 1, height, hold_v) * width;
    uint left = wrap(x, width, hold_u), right = wrap(x + 1, width, hold_u);
    return mix(mix(texels[upper + left], texels[upper + right], fx), mix(texels[lower + left], texels[lower + right], fx), fy);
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

/// Textures that go into the distance: many of their texels share a pixel, in one direction more than in the other.
/// A PSP takes one place or a level that is blurred in both directions. This looks at several places in the longer direction.
uint clear_texture(State s, Shape h, float2 at, float inv_q, int level) {
    float2 a = float2(asfloat(h.v[12]), asfloat(h.v[13])), b = float2(asfloat(h.v[26]), asfloat(h.v[27])), c = float2(asfloat(h.v[40]), asfloat(h.v[41]));
    float3 in_x = float3(c.y - b.y, a.y - c.y, b.y - a.y) * h.inv_area, in_y = float3(b.x - c.x, c.x - a.x, a.x - b.x) * h.inv_area;
    float3 u = float3(asfloat(h.v[4]), asfloat(h.v[18]), asfloat(h.v[32])), v = float3(asfloat(h.v[5]), asfloat(h.v[19]), asfloat(h.v[33])), q = float3(asfloat(h.v[6]), asfloat(h.v[20]), asfloat(h.v[34]));
    float2 right = (float2(dot(u, in_x), dot(v, in_x)) - at * dot(q, in_x)) * inv_q / (float)scale;
    float2 down = (float2(dot(u, in_y), dot(v, in_y)) - at * dot(q, in_y)) * inv_q / (float)scale;
    float2 size = float2(s.mip_columns[0], s.mip_rows[0]);
    float longer = length(right * size), shorter = length(down * size);
    float2 way = right;
    if (shorter > longer) {
        float other = longer;
        longer = shorter;
        shorter = other;
        way = down;
    }
    bool levels = (h.flags & 2u) != 0u && (s.rC6 & 4u) != 0u;
    float wanted = levels ? longer / max(shorter, 1.0) : longer;
    if (!(wanted > 1.0)) return texture_color(s, at.x, at.y, level);
    uint looks = (uint)ceil(min(wanted, (float)most_looks));
    if (levels) level = mip_level(s, longer / ((float)looks * inv_q), 1.0 / inv_q, 1.0);
    uint4 sum = 0u;
    for (uint i = 0; i < looks; ++i) {
        float2 place = at + way * (((float)i + 0.5) / (float)looks - 0.5);
        uint c4 = texture_color(s, place.x, place.y, level);
        sum += uint4(channel(c4, 0), channel(c4, 8), channel(c4, 16), channel(c4, 24));
    }
    sum = (sum + looks / 2u) / looks;
    return sum.x | (sum.y << 8) | (sum.z << 16) | (sum.w << 24);
}

)";

/// The rest of kShapeShader: compilers have a limit for the length of a text.
inline constexpr char kShapePixels[] = R"(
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

/// The plane of one value at a place, see Plane in pixel_pipeline.hpp.
int plane(Shape h, uint i, uint2 sub) { return (int)(h.v[i] + h.v[14u + i] * sub.x + h.v[28u + i] * sub.y) >> 14; }

/// u, v or q of a triangle or a sprite, see TexturePlanes in pixel_pipeline.hpp.
float texture_plane(Shape h, uint i, uint2 sub) {
    return (float)((int)(h.places[i * 3u] + h.places[i * 3u + 1u] * sub.x + h.places[i * 3u + 2u] * sub.y) >> 14) * h.unit[i];
}

/// texture_coordinate() of pixel_pipeline.cpp with ge_reciprocal(q): v / q from 16 bits of each, cut to 24 bits.
float texture_coordinate(float v, float q) {
    uint v_bits = asuint(v), q_bits = asuint(q);
    int v_exponent = (int)((v_bits >> 23) & 255u), exponent = v_exponent - (int)((q_bits >> 23) & 255u) - 31;
    if (v_exponent == 0 || exponent < -126) return 0.0;
    uint fraction = (q_bits >> 8) & 0x7FFFu, piece = reciprocals[fraction >> 8];
    uint steps = (64u * (piece >> 8) + 63u - (piece & 255u) * (fraction & 255u)) >> 7;
    uint product = (((v_bits >> 8) & 0x7FFFu) | 0x8000u) * steps;
    product &= ~0u << (uint)max((int)firstbithigh(product) - 23, 0);
    precise float result = (float)product * asfloat((uint)(min(exponent, 96) + 127) << 23);
    return (v_bits & 0x80000000u) ? -result : result;
}

bool in_triangle(float2 p, float2 a, float2 b, float2 c) {
    precise float e0 = (p.x - b.x) * (c.y - b.y) - (p.y - b.y) * (c.x - b.x);
    precise float e1 = (p.x - c.x) * (a.y - c.y) - (p.y - c.y) * (a.x - c.x);
    precise float e2 = (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x);
    return !(outside(e0, b, c) || outside(e1, c, a) || outside(e2, a, b));
}

/// The q that chooses the mip level: one for four pixels, see PixelWriter::draw_triangle().
float level_q(Shape h, uint2 at) {
    float2 a = float2(asfloat(h.v[12]), asfloat(h.v[13])), b = float2(asfloat(h.v[26]), asfloat(h.v[27])), c = float2(asfloat(h.v[40]), asfloat(h.v[41]));
    bool from_right = (h.flags & 4u) != 0u;
    uint chosen = from_right ? 2u : 1u;
    if (!in_triangle(float2((at.x & ~3u) + chosen, at.y) + 0.5, a, b, c)) {
        for (uint i = 0; i < 4u; ++i) {
            chosen = from_right ? 3u - i : i;
            if (in_triangle(float2((at.x & ~3u) + chosen, at.y) + 0.5, a, b, c)) break;
        }
    }
    return texture_plane(h, 2u, uint2((at.x & ~3u) + chosen, at.y) * 16u + 8u);
}

void ps_main(Corner i) {
    Shape h = shapes[i.shape];
    State s = states[h.state];
    uint2 spot = (uint2)i.pos.xy + uint2((uint)h.columns_back, 0u - (uint)h.rows_down) * scale, at = spot / scale, inside = spot % scale;
    g_copy = (inside.y * scale + inside.x) * 0x100000u;
    g_dither = s.through ? at : spot;
    // Flat pictures stay as they are. Between their pixels they would mix with their neighbors in the texture.
    // Pictures of the user have more texels than pixels, and those can show.
    float2 p = s.through && !(s.textured && s.mip_times[0] > 1u) ? float2(at) + 0.5 : (float2(spot) + 0.5) / (float)scale;
    precise float f[12];
    uint k;
    // Without more places than a PSP has, the texture is read at the same spots.
    bool exact = scale == 1u || (s.through && !(s.textured && s.mip_times[0] > 1u));
    [branch] if (h.kind == 2u) {
        float2 a = float2(asfloat(h.v[12]), asfloat(h.v[13])), b = float2(asfloat(h.v[26]), asfloat(h.v[27])), c = float2(asfloat(h.v[40]), asfloat(h.v[41]));
        precise float e0 = (p.x - b.x) * (c.y - b.y) - (p.y - b.y) * (c.x - b.x);
        precise float e1 = (p.x - c.x) * (a.y - c.y) - (p.y - c.y) * (a.x - c.x);
        precise float e2 = (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x);
        if (outside(e0, b, c) || outside(e1, c, a) || outside(e2, a, b)) return;
        precise float wa = e0 * h.inv_area, wb = e1 * h.inv_area, wc = e2 * h.inv_area;
        for (k = 4u; k < 7u; ++k) f[k] = asfloat(h.v[k]) * wa + asfloat(h.v[14u + k]) * wb + asfloat(h.v[28u + k]) * wc;
        uint2 sub = exact ? at * 16u + 8u : (spot * 16u + 8u) / scale;
        for (k = 0; k < 4u; ++k) f[k] = (float)clamp(plane(h, k, sub), 0, 255);
        for (k = 0; k < 3u; ++k) f[8u + k] = (float)clamp(plane(h, 8u + k, sub), 0, 255);
        f[11] = (float)clamp(plane(h, 11u, sub), 0, 255) / 256.0;
        f[7] = (float)plane(h, 7u, sub);
    } else if (h.kind == 3u) {
        float2 a = float2(asfloat(h.v[12]), asfloat(h.v[13])), b = float2(asfloat(h.v[26]), asfloat(h.v[27]));
        bool rotated = (a.x < b.x) != (a.y < b.y);
        precise float tx = (p.x - a.x) / (b.x - a.x), ty = (p.y - a.y) / (b.y - a.y);
        for (k = 0; k < 12u; ++k) f[k] = asfloat(h.v[14u + k]);
        f[4] = asfloat(h.v[4]) + (asfloat(h.v[18]) - asfloat(h.v[4])) * (rotated ? ty : tx);
        f[5] = asfloat(h.v[5]) + (asfloat(h.v[19]) - asfloat(h.v[5])) * (rotated ? tx : ty);
        f[6] = asfloat(h.v[6]) + (asfloat(h.v[20]) - asfloat(h.v[6])) * tx;
    } else {
        for (k = 0; k < 12u; ++k) f[k] = asfloat(h.v[k]);
    }
    uint col = clamp_u8(f[0]) | (clamp_u8(f[1]) << 8) | (clamp_u8(f[2]) << 16) | (clamp_u8(f[3]) << 24);
    uint sh;
    [branch] if (s.textured && (s.rD3 & 1u) == 0u) {
        if (exact && h.kind >= 2u) {
            for (k = 0; k < 3u; ++k) f[4u + k] = texture_plane(h, k, at * 16u + 8u);
        }
        precise float inv_q = f[6] != 0.0 ? 1.0 / f[6] : 0.0;
        precise float u = f[4] * inv_q, v = f[5] * inv_q;
        if (exact || h.kind < 2u) {
            u = texture_coordinate(f[4], f[6]);
            v = texture_coordinate(f[5], f[6]);
        }
        if (!(f[6] > 0.0)) u = v = 1.0 - 1.0 / 65536.0; // behind the projector: always the last texel
        int level = h.level;
        if (h.flags & 2u) {
            float columns = s.mip_columns[0], rows = s.mip_rows[0];
            precise float gradient = max(max(abs(h.g[0]) * columns, abs(h.g[1]) * rows), max(abs(h.g[2]) * columns, abs(h.g[3]) * rows));
            level = mip_level(s, gradient, exact && h.kind == 2u ? level_q(h, at) : f[6], s.through ? 1.0 : (float)scale);
        }
        uint texel;
        [branch] if (most_looks > 1u && h.kind == 2u && !s.through && (s.rC6 & 1u) != 0u) { // not where the game wants hard texels
            texel = clear_texture(s, h, float2(u, v), inv_q, level);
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

/// Comes after kShapeShader. Makes a 3D scene darker where things meet, before the program writes and paints over it. From the
/// depth of each place cs_shade() works out where it is and which way its surface looks, and then how much of what is around it
/// stands in front of that surface. cs_apply() takes the mean of the neighbors on the same surface. That is the idea of ambient
/// occlusion in screen space; the light of a real scene also depends on what the picture does not show.
/// Shadows come from the same step: something between a place and the sun that the program set. Only what is in the picture can
/// throw one, and how thick things are is a guess.
inline constexpr char kSceneConstants[] = R"(
cbuffer Shading : register(b1) {
    float2 focal, center;
    float depth_far, depth_part, strength, glow;
    uint2 corner, size; // in places
    float3 sun; // the way to the light, like place_of()
    float shadows;
    uint2 glow_size, way; // in cells
};
)";

/// Comes after kSceneConstants. Darker corners and shadows.
inline constexpr char kShadingShader[] = R"(
RWStructuredBuffer<float> shades : register(u2);

static const float kReach = 14.0; // pixels of the PSP

/// Right, down and away from the eye, all 0 where nothing was drawn.
float3 place_of(State s, int2 spot) {
    spot = clamp(spot, (int2)corner, (int2)(corner + size) - 1);
    uint2 at = (uint2)spot / scale, inside = (uint2)spot % scale;
    uint raw = vram[(inside.y * scale + inside.x) * 0x100000u + depth_place(s, at.x, at.y)];
    float away = depth_part / ((float)raw + 0.5 - depth_far);
    if (raw == 0u || raw == 65535u || !(away > 0.0)) return 0.0;
    return float3(((float2(spot) + 0.5) / (float)scale - center) / focal * away, away);
}

/// How much of the sun something takes away, from 0 to 1. `turn` between 0 and 1 is different for neighbors.
float shadow_on(State s, float3 here, float3 normal, float step, float tilt, float turn) {
    if (dot(normal, sun) < 0.05) return 0.0; // its own dark side, which the program takes care of
    const float kFar = 200.0; // pixels of the PSP
    const uint kSteps = 32u;
    float dot_size = here.z / focal.x, reach = kFar * dot_size;
    for (uint i = 0; i < kSteps; ++i) {
        float part = pow(((float)i + 0.25 + turn) / (float)(kSteps + 1u), 1.5), gone = part * reach;
        float3 at = here + sun * gone;
        if (at.z <= 0.0) break;
        float2 spot = (at.xy / at.z * focal + center) * (float)scale;
        if (any(spot < (float2)corner) || any(spot >= (float2)(corner + size))) break;
        float3 other = place_of(s, (int2)spot), way = other - here;
        float behind = at.z - other.z, thick = max(0.6 * gone, 3.0 * dot_size);
        if (other.z <= 0.0 || behind < 2.0 * step || behind > thick) continue;
        // It has to stand on the surface, not to be a part of it.
        if (dot(way, normal) - 2.0 * step < (0.05 + tilt) * length(way)) continue;
        // They fade away at the end of the guess and where the picture ends, instead of stopping at a line.
        float2 inside = min(spot - (float2)corner, (float2)(corner + size) - spot) / (float)scale;
        return saturate(3.0 - 3.0 * part) * saturate(min(inside.x, inside.y) / 60.0) * saturate(3.0 - 3.0 * behind / thick);
    }
    return 0.0;
}

[numthreads(8, 8, 1)]
void cs_shade(uint3 spot : SV_DispatchThreadID) {
    if (any(spot.xy >= size)) return;
    State s = states[0];
    int2 at = (int2)(corner + spot.xy);
    float3 here = place_of(s, at);
    float shade = 1.0;
    if (here.z > 0.0) {
        int next = (int)scale;
        float3 left = place_of(s, at - int2(next, 0)), right = place_of(s, at + int2(next, 0));
        float3 up = place_of(s, at - int2(0, next)), down = place_of(s, at + int2(0, next));
        float3 over = abs(right.z - here.z) < abs(here.z - left.z) ? right - here : here - left;
        float3 along = abs(down.z - here.z) < abs(here.z - up.z) ? down - here : here - up;
        float3 normal = cross(over, along);
        normal *= (dot(normal, here) > 0.0 ? -1.0 : 1.0) / max(length(normal), 1.0e-20);
        // Far away one step of the depth is larger than a pixel, and surfaces look like stairs.
        // `tilt` is how much steeper than it is that can make a surface look.
        float step = here.z * here.z / abs(depth_part), tilt = step * focal.x / here.z, sure = saturate(1.3 - 2.0 * tilt);
        if (shadows > 0.0) {
            float turn = (float)(((spot.x & 3u) * 4u + (spot.y & 3u)) * 7u % 16u) / 16.0;
            shade = 1.0 - 0.6 * shadows * sure * shadow_on(s, here, normal, step, tilt, turn);
        }
        float reach = kReach / focal.x * here.z, sum = 0.0;
        const uint kLooks = 16u;
        float turn = (float)((spot.x & 3u) * 4u + (spot.y & 3u)) * 0.3927;
        for (uint i = 0; i < kLooks && strength > 0.0; ++i) {
            float angle = turn + (float)i * 2.39996, far = sqrt(((float)i + 0.5) / (float)kLooks) * kReach * (float)scale;
            float3 other = place_of(s, at + (int2)round(float2(cos(angle), sin(angle)) * far));
            if (other.z <= 0.0) continue;
            float3 way = other - here;
            float apart = length(way);
            sum += max(0.0, (dot(way, normal) - 2.0 * step) / max(apart, 1.0e-20) - 0.05 - tilt) * saturate(2.0 - apart / reach);
        }
        shade *= 1.0 - saturate(5.0 * sum / (float)kLooks) * sure * strength;
    }
    shades[spot.y * size.x + spot.x] = shade;
}

[numthreads(8, 8, 1)]
void cs_apply(uint3 spot : SV_DispatchThreadID) {
    if (any(spot.xy >= size)) return;
    State s = states[0];
    int2 spot_at = (int2)(corner + spot.xy);
    float here = place_of(s, spot_at).z;
    if (here <= 0.0) return;
    float sum = 0.0, count = 0.0;
    for (int y = -2; y < 2; ++y) {
        for (int x = -2; x < 2; ++x) {
            int2 near = clamp((int2)spot.xy + int2(x, y), 0, (int2)size - 1);
            if (abs(place_of(s, (int2)corner + near).z - here) > here * 0.05) continue;
            sum += shades[near.y * (int)size.x + near.x];
            count += 1.0;
        }
    }
    float shade = count > 0.0 ? sum / count : 1.0;
    if (shade > 0.995) return;
    uint2 at = (uint2)spot_at / scale, inside = (uint2)spot_at % scale;
    g_copy = (inside.y * scale + inside.x) * 0x100000u;
    uint place = (s.color_base + at.y * s.color_stride + at.x * (s.format == 3u ? 4u : 2u)) >> 1;
    uint before = load_color(s.format, place), c = before & 0xFF000000u;
    for (uint sh = 0; sh < 24u; sh += 8u) c |= (uint)((float)channel(before, sh) * shade + 0.5) << sh;
    store_color(s.format, place, c, c);
}
)";

/// Comes after kSceneConstants. Light around the bright places of a scene, as eyes and cameras see it: cs_bright() keeps what is
/// brighter than a limit in a small picture, cs_blur() spreads that out, one direction at a time, and cs_glow() adds it.
inline constexpr char kGlowShader[] = R"(
RWStructuredBuffer<float3> cells : register(u3); // the picture twice: cs_blur() reads one and writes the other

static const uint kCell = 2; // pixels of the PSP in each direction
static const float kLimit = 0.7;

float3 color_of(uint before) { return float3(channel(before, 0u), channel(before, 8u), channel(before, 16u)) / 255.0; }
uint color_place(State s, uint2 spot) {
    uint2 at = spot / scale, inside = spot % scale;
    g_copy = (inside.y * scale + inside.x) * 0x100000u;
    return (s.color_base + at.y * s.color_stride + at.x * (s.format == 3u ? 4u : 2u)) >> 1;
}

[numthreads(8, 8, 1)]
void cs_bright(uint3 spot : SV_DispatchThreadID) {
    if (any(spot.xy >= glow_size)) return;
    State s = states[0];
    float3 sum = 0.0;
    uint side = kCell * scale, step = max(1u, side / 4u), count = 0u;
    for (uint y = step / 2u; y < side; y += step) {
        for (uint x = step / 2u; x < side; x += step) {
            uint2 at = corner + min(spot.xy * side + uint2(x, y), size - 1u);
            float3 c = color_of(load_color(s.format, color_place(s, at)));
            sum += c * smoothstep(kLimit, 1.0, max(c.r, max(c.g, c.b)));
            ++count;
        }
    }
    cells[spot.y * glow_size.x + spot.x] = sum / (float)count;
}

[numthreads(8, 8, 1)]
void cs_blur(uint3 spot : SV_DispatchThreadID) {
    if (any(spot.xy >= glow_size)) return;
    uint half_size = glow_size.x * glow_size.y, from = way.x != 0u ? 0u : half_size;
    float3 sum = 0.0;
    float whole = 0.0;
    for (int i = -12; i <= 12; ++i) {
        int2 at = (int2)spot.xy + i * (int2)way;
        float part = exp(-(float)(i * i) / 50.0);
        whole += part;
        if (all(at >= 0) && all(at < (int2)glow_size)) sum += part * cells[from + at.y * (int)glow_size.x + at.x];
    }
    cells[half_size - from + spot.y * glow_size.x + spot.x] = sum / whole;
}

[numthreads(8, 8, 1)]
void cs_glow(uint3 spot : SV_DispatchThreadID) {
    if (any(spot.xy >= size)) return;
    float2 at = (float2(spot.xy) + 0.5) / (float)(kCell * scale) - 0.5, part = frac(at);
    int2 first = (int2)floor(at), last = (int2)glow_size - 1;
    float3 light = 0.0;
    for (int i = 0; i < 4; ++i) {
        int2 step = int2(i & 1, i >> 1), cell = clamp(first + step, 0, last);
        light += cells[cell.y * (int)glow_size.x + cell.x] * (step.x ? part.x : 1.0 - part.x) * (step.y ? part.y : 1.0 - part.y);
    }
    light *= 0.7 * glow;
    if (max(light.r, max(light.g, light.b)) < 0.002) return;
    State s = states[0];
    uint place = color_place(s, corner + spot.xy), before = load_color(s.format, place);
    float3 c = color_of(before);
    uint3 lit = (uint3)((c + light * (1.0 - c)) * 255.0 + 0.5); // never more than white
    uint after = (before & 0xFF000000u) | lit.r | (lit.g << 8) | (lit.b << 16);
    store_color(s.format, place, after, after);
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

/// Makes a texture of something that was drawn. With `times` 1 from the copy that programs see, otherwise with that many
/// texels from inside of each pixel in both directions, so that it stays as sharp as it was drawn.
inline constexpr char kTextureShader[] = R"(
cbuffer Copy : register(b0) { uint start, stride, format, width, height, scale, target, times; };
Buffer<uint> vram : register(t0);
Buffer<uint> full_colors : register(t1);
RWBuffer<uint> texels : register(u0);
[numthreads(8, 8, 1)]
void cs_main(uint3 at : SV_DispatchThreadID) {
    if (at.x >= width * times || at.y >= height * times) return;
    uint2 pixel = at.xy / times, inside = at.xy % times * (scale / times) + scale / times / 2u;
    uint place = (inside.y * scale + inside.x) * 0x100000u + start + pixel.y * stride + pixel.x * (format == 3u ? 2u : 1u);
    uint c = 0u, raw = vram[place];
    if (format == 3u) {
        c = raw | (vram[place + 1u] << 16);
    } else {
        c = expand_color(format, raw);
#ifdef SMOOTH
        c = smooth_color(full_colors[place], c, raw);
#endif
        if (format == 0u) c |= 0xFF000000u;
    }
    texels[target + at.y * width * times + at.x] = c;
}
)";

/// Puts the copies of a picture together, for a file or another step (cs_main) or for a window (vs_main, ps_main).
/// cs_edges, cs_enlarge and cs_crisp then make a better one of it.
inline constexpr char kPictureShader[] = R"(
cbuffer Picture : register(b0) {
    uint start, stride, format, width, height, scale, from_pixels, crispness;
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

float3 seen(int2 at) {
    at = clamp(at, 0, int2(width, height) - 1);
    uint c = pixels[at.y * width + at.x];
    return float3(c & 255u, (c >> 8) & 255u, (c >> 16) & 255u) / 255.0;
}
float light(int2 at) { return dot(seen(at), float3(0.299, 0.587, 0.114)); }
void put(uint3 spot, float3 color) {
    uint3 c = (uint3)(saturate(color) * 255.0 + 0.5);
    picture[spot.y * width + spot.x] = c.x | (c.y << 8) | (c.z << 16) | 0xFF000000u;
}

/// Slanted lines are drawn as steps. This follows a step to both of its ends, and mixes a pixel with the one across the
/// line, more the nearer it is to an end. That is the idea of FXAA, which Timothy Lottes published.
[numthreads(8, 8, 1)]
void cs_edges(uint3 spot : SV_DispatchThreadID) {
    if (spot.x >= width || spot.y >= height) return;
    int2 at = int2(spot.xy);
    float m = light(at), n = light(at + int2(0, -1)), s = light(at + int2(0, 1)), w = light(at + int2(-1, 0)), e = light(at + int2(1, 0));
    float most = max(m, max(max(n, s), max(w, e))), least = min(m, min(min(n, s), min(w, e)));
    if (most - least < max(0.04, most * 0.125)) {
        put(spot, seen(at));
        return;
    }
    float nw = light(at + int2(-1, -1)), ne = light(at + int2(1, -1)), sw = light(at + int2(-1, 1)), se = light(at + int2(1, 1));
    bool flat_line = abs(n + s - 2.0 * m) * 2.0 + abs(ne + se - 2.0 * e) + abs(nw + sw - 2.0 * w) >=
                     abs(w + e - 2.0 * m) * 2.0 + abs(nw + ne - 2.0 * n) + abs(sw + se - 2.0 * s);
    float before = flat_line ? n : w, after = flat_line ? s : e;
    bool first = abs(before - m) >= abs(after - m);
    int2 along = flat_line ? int2(1, 0) : int2(0, 1), across = along.yx * (first ? -1 : 1);
    float other = first ? before : after, middle = (m + other) * 0.5, limit = abs(other - m) * 0.25;
    float2 end = 0.0, away = 24.0;
    for (uint side = 0; side < 2u; ++side) {
        for (int i = 1; i <= 24; ++i) {
            int2 next = at + along * (side ? i : -i);
            end[side] = (light(next) + light(next + across)) * 0.5 - middle;
            if (abs(end[side]) >= limit) {
                away[side] = (float)i;
                break;
            }
        }
    }
    float nearest = min(away.x, away.y), at_end = away.x < away.y ? end.x : end.y;
    float part = (m < middle) != (at_end < 0.0) ? 0.5 - nearest / (away.x + away.y) : 0.0;
    put(spot, lerp(seen(at), seen(at + across), max(part, 0.0)));
}

/// Makes the picture `across` x `down` pixels large. Around each new pixel this finds out in which direction the lines go, and
/// takes more from the pixels along a line than from those across it. That is the idea of AMD's FidelityFX Super Resolution 1.
[numthreads(8, 8, 1)]
void cs_enlarge(uint3 spot : SV_DispatchThreadID) {
    if (spot.x >= (uint)across || spot.y >= (uint)down) return;
    float2 middle = (float2(spot.xy) + 0.5) * float2(width, height) / float2(across, down) - 0.5;
    int2 first = (int2)floor(middle);
    float2 part = middle - floor(middle);
    float xx = 0.0, yy = 0.0, xy = 0.0;
    float3 least = 1.0, most = 0.0;
    for (int i = 0; i < 4; ++i) {
        int2 inside = int2(i & 1, i >> 1), at = first + inside;
        float near = (inside.x ? part.x : 1.0 - part.x) * (inside.y ? part.y : 1.0 - part.y);
        float2 change = float2(light(at + int2(1, 0)) - light(at - int2(1, 0)), light(at + int2(0, 1)) - light(at - int2(0, 1)));
        xx += near * change.x * change.x;
        yy += near * change.y * change.y;
        xy += near * change.x * change.y;
        least = min(least, seen(at));
        most = max(most, seen(at));
    }
    float2 difference = float2(xx - yy, 2.0 * xy);
    float clear = length(difference) / max(xx + yy, 0.0001); // 1: only one direction, 0: none
    float angle = clear > 0.0 ? 0.5 * atan2(difference.y, difference.x) : 0.0;
    float2 over = float2(cos(angle), sin(angle));
    float3 sum = 0.0;
    float weights = 0.0;
    for (int y = -1; y <= 2; ++y) {
        for (int x = -1; x <= 2; ++x) {
            float2 away = float2(x, y) - part;
            float r = min(length(float2(dot(away, over), dot(away, float2(-over.y, over.x)) * lerp(1.0, 0.6, clear))), 2.0);
            // Catmull-Rom's curve
            float weight = r < 1.0 ? (1.5 * r - 2.5) * r * r + 1.0 : ((-0.5 * r + 2.5) * r - 4.0) * r + 2.0;
            sum += seen(first + int2(x, y)) * weight;
            weights += weight;
        }
    }
    uint3 c = (uint3)(clamp(sum / weights, least, most) * 255.0 + 0.5);
    picture[spot.y * (uint)across + spot.x] = c.x | (c.y << 8) | (c.z << 16) | 0xFF000000u;
}

/// More contrast between neighbors, less where there is much already, so that no light borders appear. That is the idea of
/// Contrast Adaptive Sharpening, which AMD published.
[numthreads(8, 8, 1)]
void cs_crisp(uint3 spot : SV_DispatchThreadID) {
    if (spot.x >= width || spot.y >= height) return;
    int2 at = int2(spot.xy);
    float3 m = seen(at), n = seen(at + int2(0, -1)), s = seen(at + int2(0, 1)), w = seen(at + int2(-1, 0)), e = seen(at + int2(1, 0));
    float3 least = min(m, min(min(n, s), min(w, e))), most = max(m, max(max(n, s), max(w, e)));
    float3 room = sqrt(saturate(min(least, 1.0 - most) / max(most, 1.0 / 255.0)));
    float3 weight = -room * lerp(0.0, 0.2, (float)crispness / 100.0);
    put(spot, clamp((m + (n + s + w + e) * weight) / (1.0 + 4.0 * weight), least, most));
}
)";

} // namespace anypsp::gpu

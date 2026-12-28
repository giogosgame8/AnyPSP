// Fonts: the PSP's own format, outlines, and the font library.
#include "font/outline_font.hpp"
#include "font/pgf_font.hpp"
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceFont/font_styles.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

using anypsp::font::Font;
using anypsp::font::Glyph;
using Bytes = std::vector<uint8_t>;

class BitWriter {
public:
    void add(uint32_t value, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i, ++m_bit) {
            if (m_bit % 8 == 0) m_data.push_back(0);
            m_data.back() = static_cast<uint8_t>(m_data.back() | (((value >> i) & 1u) << (m_bit % 8)));
        }
    }
    bool aligned() const { return m_bit % 8 == 0; }
    const Bytes& data() const { return m_data; }

private:
    Bytes m_data;
    size_t m_bit = 0;
};

void put32(Bytes& data, size_t at, uint32_t value) {
    for (size_t i = 0; i < 4; ++i) data[at + i] = static_cast<uint8_t>(value >> (i * 8));
}

/// A font with one character, `A`: 3 x 2 pixels, "1 1 1 / 2 3 4", and a shadow of one pixel.
Bytes tiny_pgf(bool by_columns = false) {
    BitWriter glyph;
    const auto picture = [&](uint32_t w, uint32_t h, int32_t left, int32_t top, uint32_t flags) {
        glyph.add(w, 7);
        glyph.add(h, 7);
        glyph.add(static_cast<uint32_t>(left) & 127u, 7);
        glyph.add(static_cast<uint32_t>(top) & 127u, 7);
        glyph.add(flags, 6);
    };
    constexpr uint32_t kOwnSize = 48, kShadowSize = 8;
    glyph.add(kOwnSize, 14);
    picture(3, 2, -1, 5, by_columns ? 2 : 1);
    glyph.add(0x51 >> 5, 2);
    glyph.add((0x51 >> 3) & 3, 2);
    glyph.add(0x51 & 7, 3);
    glyph.add(9, 9);
    for (const int32_t value : {192, 128, -64, -96, 320, 700, 256, 1152}) glyph.add(static_cast<uint32_t>(value), 32);
    // Below 8: the next value that many times and once more. From 8: copy 16 minus that many.
    const std::vector<uint32_t> pixels = by_columns ? std::vector<uint32_t>{10, 1, 2, 1, 3, 1, 4}
                                                    : std::vector<uint32_t>{2, 1, 13, 2, 3, 4};
    for (const uint32_t v : pixels) glyph.add(v, 4);
    while (glyph.data().size() < kOwnSize || !glyph.aligned()) glyph.add(0, 1);
    glyph.add(kShadowSize, 14);
    picture(1, 1, -4, 6, 1);
    glyph.add(15, 4);
    glyph.add(7, 4);
    while (glyph.data().size() < kOwnSize + kShadowSize || !glyph.aligned()) glyph.add(0, 1);

    constexpr size_t kHeader = 0x188;
    Bytes file(kHeader);
    file[2] = kHeader & 0xff;
    file[3] = kHeader >> 8;
    std::copy_n("PGF0", 4, file.begin() + 4);
    put32(file, 0x08, 2);
    put32(file, 0x10, 3); // characters: @, A, B
    put32(file, 0x14, 1);
    put32(file, 0x18, 8);
    put32(file, 0x1c, 8);
    file[0x22] = 4;
    put32(file, 0x24, 648);
    put32(file, 0x2c, 8192);
    file[0x35] = 'T';
    file[0xb6] = '@';
    for (uint32_t i = 0; i < 10; ++i) put32(file, 0xd4 + i * 4, 100 + i);
    file[0xfc] = 3;
    file[0xfe] = 2;
    for (const int v : {0xff, 0, 0xff, 0}) file.push_back(static_cast<uint8_t>(v)); // only A has a picture
    file.insert(file.end(), 4, 0);                                                 // which is the first one
    file.insert(file.end(), glyph.data().begin(), glyph.data().end());
    return file;
}

void put16be(Bytes& data, uint32_t value) {
    data.push_back(static_cast<uint8_t>(value >> 8));
    data.push_back(static_cast<uint8_t>(value));
}

/// A font with 100 units per em whose `A` is a square of 50 units with a square hole of 25.
Bytes tiny_ttf() {
    const auto words = [](std::initializer_list<int> values) {
        Bytes data;
        for (const int v : values) put16be(data, static_cast<uint32_t>(v));
        return data;
    };
    Bytes glyph = words({2, 0, 0, 50, 50, 3, 7, 0});
    glyph.insert(glyph.end(), 8, 1); // all points are on the line and have long coordinates
    const Bytes x = words({0, 0, 50, 0, -40, 25, 0, -25}), y = words({0, 50, 0, -50, 10, 0, 25, 0});
    glyph.insert(glyph.end(), x.begin(), x.end());
    glyph.insert(glyph.end(), y.begin(), y.end());
    Bytes head(54), hhea(36);
    head[19] = 100;
    hhea[35] = 1;
    const std::vector<std::pair<std::string, Bytes>> tables = {
        {"cmap", words({0, 1, 3, 1, 0, 12, 4, 32, 0, 4, 0, 0, 0, 'A', 0xffff, 0, 'A', 0xffff, 1 - 'A', 1, 0, 0})},
        {"glyf", glyph},
        {"head", head},
        {"hhea", hhea},
        {"hmtx", words({60, 0, 0})},
        {"loca", words({0, 0, static_cast<int>(glyph.size() / 2)})},
        {"maxp", words({0, 1, 2})},
    };
    Bytes file = words({1, 0, static_cast<int>(tables.size()), 0, 0, 0}), body;
    const size_t start = file.size() + tables.size() * 16;
    for (const auto& [name, data] : tables) {
        file.insert(file.end(), name.begin(), name.end());
        for (const size_t value : {size_t{0}, start + body.size(), data.size()}) {
            put16be(file, static_cast<uint32_t>(value >> 16));
            put16be(file, static_cast<uint32_t>(value & 0xffff));
        }
        body.insert(body.end(), data.begin(), data.end());
    }
    file.insert(file.end(), body.begin(), body.end());
    return file;
}

void pgf_tests() {
    for (const bool by_columns : {false, true}) {
        const auto font = anypsp::font::PgfFont::open(tiny_pgf(by_columns));
        EXPECT_TRUE(font != nullptr);
        if (!font) return;
        EXPECT_EQ(font->point_size(), 10.125f);
        EXPECT_EQ(font->resolution(), 128.0f);
        EXPECT_EQ(font->metrics().max_ascender, 100);
        EXPECT_EQ(font->metrics().max_height, 109);
        EXPECT_EQ(font->table_bytes(), 8u);
        Glyph g;
        EXPECT_TRUE(font->find('A', false, g) == Font::Result::Found);
        EXPECT_EQ(g.width, 3u);
        EXPECT_EQ(g.left, -1);
        EXPECT_EQ(g.top, 5);
        EXPECT_EQ(g.shadow_flags, 0x51);
        EXPECT_EQ(g.shadow_id, 9);
        EXPECT_EQ(g.bearing_vx, -96);
        EXPECT_EQ(g.advance_h, 256);
        // By columns: 1 2 / 1 3 / 1 4
        EXPECT_TRUE(g.pixels == (Bytes{1, 1, 1, 2, 3, 4}));
        EXPECT_TRUE(font->find('A', true, g) == Font::Result::Found);
        EXPECT_EQ(g.width, 1u);
        EXPECT_EQ(g.top, 6);
        EXPECT_EQ(g.advance_h, 256);
        EXPECT_TRUE(g.pixels == Bytes{7});
        EXPECT_TRUE(font->find('B', false, g) == Font::Result::Missing);
        EXPECT_TRUE(font->find(0xffff, false, g) == Font::Result::Missing);
        EXPECT_TRUE(font->find(1, false, g) == Font::Result::Empty);
    }
    // Damaged files must not crash.
    const Bytes good = tiny_pgf();
    for (size_t size = 0; size < good.size(); ++size) {
        const auto font = anypsp::font::PgfFont::open(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size)));
        Glyph g;
        if (font) font->find('A', true, g);
    }
}

void outline_tests() {
    const auto outlines = anypsp::font::Outlines::open(tiny_ttf());
    EXPECT_TRUE(outlines != nullptr);
    if (!outlines) return;
    EXPECT_EQ(outlines->index('A'), 1u);
    EXPECT_EQ(outlines->index('B'), 0u);
    anypsp::font::Metrics metrics;
    metrics.max_advance_x = metrics.max_advance_y = 4000;
    metrics.max_ascender = 1000;
    metrics.max_bitmap_width = metrics.max_bitmap_height = 32;
    anypsp::font::OutlineFont font({outlines}, metrics, 72.0f, 20.0f, 1); // 20 pixels
    Glyph g;
    EXPECT_TRUE(font.find('A', false, g) == Font::Result::Found);
    EXPECT_EQ(g.width, 10u);
    EXPECT_EQ(g.height, 10u);
    EXPECT_EQ(g.top, 10);
    EXPECT_EQ(g.advance_h, 12 * 64);
    EXPECT_EQ(g.pixels[0], 15); // the frame
    EXPECT_EQ(g.pixels[5 * 10 + 5], 0); // the hole, from 2 to 7
    EXPECT_EQ(g.pixels[5 * 10 + 8], 15);
    EXPECT_TRUE(font.find('A', true, g) == Font::Result::Found);
    EXPECT_EQ(g.width, 13u);
    EXPECT_EQ(g.left, -4);
    EXPECT_EQ(g.top, 9);
    EXPECT_TRUE(font.find('B', false, g) == Font::Result::Missing);
    const Bytes good = tiny_ttf();
    for (size_t i = 0; i < good.size(); ++i) {
        Bytes bad = good;
        bad[i] = 0xff;
        if (const auto broken = anypsp::font::Outlines::open(std::move(bad))) broken->shape(broken->index('A'));
    }
    // A computer without fonts shows boxes.
    anypsp::font::OutlineFont boxes({}, metrics, 72.0f, 20.0f, 1);
    EXPECT_TRUE(boxes.find('A', false, g) == Font::Result::Found && g.width > 0);
    EXPECT_TRUE(boxes.find(' ', false, g) == Font::Result::Found && g.width == 0 && g.advance_h > 0);
}

void style_tests() {
    using namespace anypsp::prx;
    FontStyle style;
    EXPECT_EQ(find_font(style, 128), 0);
    EXPECT_EQ(find_optimum_font(style, 128), 0);
    style.h = 10.0f;
    style.family = 2;
    style.style = 5;
    style.language = 2;
    EXPECT_EQ(find_optimum_font(style, 128), 6);
    EXPECT_EQ(find_font(style, 128), -1);
    style.h = 7.0f;
    EXPECT_EQ(find_font(style, 128), 14);
    style = {};
    style.file = "ltn5.pgf";
    EXPECT_EQ(find_font(style, 128), 6);
    style.style = 1;
    EXPECT_EQ(find_optimum_font(style, 128), 0);
}

constexpr uint32_t kAlloc = 0x08800000u, kFree = 0x08800004u;
uint32_t g_next = 0, g_blocks = 0;
void on_alloc(anypsp::CpuContext* ctx) {
    ctx->r[2] = g_next;
    g_next += (ctx->r[5] + 15u) & ~15u;
    ++g_blocks;
}
void on_free(anypsp::CpuContext*) { --g_blocks; }

void library_tests() {
    using namespace anypsp;
    nid::NidRegistry nids;
    prx::register_sce_font(nids);
    GuestMemory mem;
    DispatchTable table;
    table.register_function(kAlloc, &on_alloc);
    table.register_function(kFree, &on_free);
    CpuContext ctx;
    ctx.mem = &mem;
    ctx.dispatch_table = &table;
    ctx.r[29] = 0x09F00000u;
    g_next = 0x08A00000u;
    g_blocks = 0;
    const auto call = [&](const char* name, std::initializer_list<uint32_t> args) {
        const auto* entry = nids.lookup("sceLibFont", nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->handler && entry->implemented);
        uint32_t reg = 4;
        for (const uint32_t arg : args) ctx.r[reg++] = arg;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    constexpr uint32_t kParams = 0x08900000u, kError = 0x08900040u, kFile = 0x08901000u, kImage = 0x08900050u,
                       kBuffer = 0x08902000u, kInfo = 0x08903000u;
    mem.write_u32(kParams + 4, 2);
    EXPECT_EQ(call("sceFontNewLib", {kParams, kError}), 0u);
    EXPECT_EQ(mem.read_u32(kError), 0x80460003u);
    mem.write_u32(kParams + 12, kAlloc);
    mem.write_u32(kParams + 16, kFree);
    const uint32_t library = call("sceFontNewLib", {kParams, kError});
    EXPECT_TRUE(library != 0);
    EXPECT_EQ(mem.read_u32(kError), 0u);
    EXPECT_EQ(call("sceFontGetNumFontList", {library, kError}), 18u);

    const Bytes file = tiny_pgf();
    mem.write_block(kFile, file.data(), file.size());
    const auto size = static_cast<uint32_t>(file.size());
    const uint32_t first = call("sceFontOpenUserMemory", {library, kFile, size, kError});
    const uint32_t second = call("sceFontOpenUserMemory", {library, kFile, size, kError});
    EXPECT_TRUE(first != 0 && second != 0 && first != second);
    EXPECT_EQ(call("sceFontOpen", {library, 0, 0, kError}), 0u);
    EXPECT_EQ(mem.read_u32(kError), 0x80460009u);
    EXPECT_EQ(call("sceFontClose", {second}), 0u);
    EXPECT_EQ(call("sceFontGetCharInfo", {second, 'A', kInfo}), 0u); // the font is still open

    // Half a pixel to the right spreads each column over two, and drawing adds to the picture.
    mem.write_u32(kImage, 2);
    mem.write_u32(kImage + 4, 32);
    mem.write_u32(kImage + 8, 64);
    mem.write_u16(kImage + 12, 8);
    mem.write_u16(kImage + 14, 8);
    mem.write_u16(kImage + 16, 8);
    mem.write_u32(kImage + 20, kBuffer);
    mem.write_u8(kBuffer + 9, 0xF8);
    EXPECT_EQ(call("sceFontGetCharGlyphImage", {first, 'A', kImage}), 0u);
    EXPECT_EQ(mem.read_u8(kBuffer), 0);
    EXPECT_EQ(mem.read_u8(kBuffer + 8), 9);
    EXPECT_EQ(mem.read_u8(kBuffer + 9), 0xFF);
    EXPECT_EQ(mem.read_u8(kBuffer + 11), 8);
    // 4 bits: the left pixel is in the lower half. The clip leaves out all but one column.
    mem.write_u32(kImage, 0);
    mem.write_u32(kImage + 4, 0);
    mem.write_u32(kImage + 8, 0);
    mem.write_u32(kImage + 20, kBuffer + 0x100);
    EXPECT_EQ(call("sceFontGetCharGlyphImage_Clip", {first, 'A', kImage, 1, 0, 1, 8}), 0u);
    EXPECT_EQ(mem.read_u8(kBuffer + 0x100), 0x10);
    EXPECT_EQ(mem.read_u8(kBuffer + 0x108), 0x30);

    // A missing character is replaced by the one that the program chose.
    EXPECT_EQ(call("sceFontSetAltCharacterCode", {library, 'A'}), 0u);
    EXPECT_EQ(call("sceFontGetCharImageRect", {first, 'Z', kInfo}), 0u);
    EXPECT_EQ(mem.read_u32(kInfo), 0x00020003u);
    EXPECT_EQ(call("sceFontGetShadowImageRect", {first, 'A', kInfo}), 0u);
    EXPECT_EQ(mem.read_u32(kInfo), 0x00010001u);
    EXPECT_EQ(call("sceFontClose", {first}), 0u);
    EXPECT_EQ(call("sceFontGetCharInfo", {first, 'A', kInfo}), 0x80460003u);

    // The PSP's own fonts exist, whatever this computer has to draw them with.
    const uint32_t latin = call("sceFontOpen", {library, 1, 0, kError});
    EXPECT_TRUE(latin != 0);
    EXPECT_EQ(call("sceFontGetFontInfo", {latin, kInfo}), 0u);
    EXPECT_EQ(mem.read_u32(kInfo), 1455u);
    EXPECT_EQ(mem.read_cstr(kInfo + 92 + 96), std::string("ltn0.pgf"));
    EXPECT_EQ(call("sceFontGetCharInfo", {latin, 'H', kInfo}), 0u);
    EXPECT_TRUE(mem.read_u32(kInfo) > 4 && mem.read_u32(kInfo) <= 23);

    ctx.f[12] = 144.0f;
    ctx.f[13] = 144.0f;
    EXPECT_EQ(call("sceFontSetResolution", {library}), 0u);
    ctx.f[12] = 10.0f;
    call("sceFontPointToPixelH", {library, kError});
    EXPECT_EQ(ctx.f[0], 20.0f);
    EXPECT_EQ(call("sceFontDoneLib", {library}), 0u);
    EXPECT_EQ(g_blocks, 0u); // all memory came back
}

} // namespace

void run_font_tests() {
    pgf_tests();
    outline_tests();
    style_tests();
    library_tests();
}

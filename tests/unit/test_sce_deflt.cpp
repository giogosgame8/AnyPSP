#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <array>
#include <string>

void run_deflt_tests() {
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    ctx.mem = &mem;
    auto call = [&](const char* name, uint32_t a, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
        const auto* entry = nids.lookup("sceDeflt", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        if (!entry || !entry->handler) return 0xffffffffu;
        ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = c; ctx.r[7] = d;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    // Independent Python zlib vectors. The gzip header includes extra, name,
    // comment and header CRC fields.
    constexpr std::array<uint8_t, 28> raw = {
        0xcb,0x48,0xcd,0xc9,0xc9,0x57,0x08,0x08,0x0e,0x50,0x48,0xce,0xcf,0x2d,
        0x28,0x4a,0x2d,0x2e,0xce,0xcc,0xcf,0x53,0x54,0xc8,0x18,0xec,0xc2,0x00
    };
    constexpr std::array<uint8_t, 34> zlib = {
        0x78,0x9c,0xcb,0x48,0xcd,0xc9,0xc9,0x57,0x08,0x08,0x0e,0x50,0x48,0xce,
        0xcf,0x2d,0x28,0x4a,0x2d,0x2e,0xce,0xcc,0xcf,0x53,0x54,0xc8,0x18,0xec,
        0xc2,0x00,0xd7,0xf1,0x41,0xd1
    };
    constexpr std::array<uint8_t, 71> gzip = {
        0x1f,0x8b,0x08,0x1e,0x00,0x00,0x00,0x00,0x00,0x03,0x03,0x00,0x78,0x79,
        0x7a,0x74,0x72,0x61,0x63,0x6b,0x2e,0x62,0x69,0x6e,0x00,0x63,0x6f,0x6d,
        0x6d,0x65,0x6e,0x74,0x00,0xd4,0x1a,0xcb,0x48,0xcd,0xc9,0xc9,0x57,0x08,
        0x08,0x0e,0x50,0x48,0xce,0xcf,0x2d,0x28,0x4a,0x2d,0x2e,0xce,0xcc,0xcf,
        0x53,0x54,0xc8,0x18,0xec,0xc2,0x00,0xca,0xf8,0xc8,0x08,0xb8,0x00,0x00,0x00
    };
    constexpr uint32_t src = 0x08900000, dst = 0x08a00000, crc = dst + 0x1000;
    std::string expected;
    for (int i = 0; i < 8; ++i) expected += "hello PSP compression! ";
    auto verify = [&] {
        std::string result(expected.size(), '\0');
        mem.read_block(dst, result.data(), result.size());
        EXPECT_EQ(result, expected);
        EXPECT_EQ(mem.read_u32(crc), 0x08c8f8cau);
    };
    mem.write_block(src, raw.data(), raw.size());
    EXPECT_EQ(call("sceDeflateDecompress", dst, 184, src, crc), 184u);
    verify();
    mem.write_block(src, zlib.data(), zlib.size());
    EXPECT_EQ(call("sceZlibIsValid", src), 1u);
    EXPECT_EQ(call("sceZlibGetCompressedData", src), src + 2);
    EXPECT_EQ(call("sceZlibDecompress", dst, 184, src, crc), 184u);
    verify();
    mem.write_block(src, gzip.data(), gzip.size());
    EXPECT_EQ(call("sceGzipIsValid", src), 1u);
    EXPECT_EQ(call("sceGzipGetCompressedData", src), src + 35);
    EXPECT_EQ(mem.read_cstr(call("sceGzipGetName", src)), std::string("track.bin"));
    EXPECT_EQ(mem.read_cstr(call("sceGzipGetComment", src)), std::string("comment"));
    EXPECT_EQ(call("sceGzipDecompress", dst, 184, src, crc), 184u);
    verify();
    EXPECT_EQ(call("sceGzipDecompress", dst, 10, src, crc), 0x80000104u);
    mem.write_u8(src + 63, 0);
    EXPECT_EQ(call("sceGzipDecompress", dst, 184, src, crc), 0x80000108u);
    EXPECT_EQ(call("sceZlibDecompress", dst, 184, 0, crc), 0x80000103u);
    EXPECT_EQ(call("sceGzipIsValid", 0), 0u);
    EXPECT_EQ(call("sceZlibIsValid", 0), 0u);
}

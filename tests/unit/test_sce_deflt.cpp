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

    // sceGzipGetInfo / sceZlibGetInfo: signatures from the public Vita
    // kernel header for the same Sony gzip/zlib utility API family. The
    // 5th+ arguments arrive in $t0/$t1 per the PSP EABI.
    constexpr uint32_t sp = 0x08b00000;
    constexpr uint32_t o_extra = sp + 0x100, o_name = o_extra + 0x10,
                       o_comment = o_name + 0x10, o_crc = o_comment + 0x10,
                       o_data = o_crc + 0x10, o_cmf = o_data + 0x10,
                       o_flg = o_cmf + 0x10, o_dictid = o_flg + 0x10;
    auto call_stack = [&](const char* name, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                          uint32_t e, uint32_t f) {
        const auto* entry = nids.lookup("sceDeflt", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        if (!entry || !entry->handler) return 0xffffffffu;
        ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = c; ctx.r[7] = d;
        ctx.r[8] = e; ctx.r[9] = f;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    auto zero_outs = [&] {
        for (uint32_t a : {o_extra, o_name, o_comment, o_crc, o_data, o_cmf, o_flg, o_dictid})
            mem.write_u32(a, 0xdeadbeefu);
    };

    // Full-featured gzip header: FHCRC|FEXTRA|FNAME|FCOMMENT.
    mem.write_block(src, gzip.data(), gzip.size());
    zero_outs();
    EXPECT_EQ(call_stack("sceGzipGetInfo", src, o_extra, o_name, o_comment, o_crc, o_data), 0u);
    EXPECT_EQ(mem.read_u32(o_extra), src + 12); // extra payload after its length prefix
    EXPECT_EQ(mem.read_u32(o_name), src + 15);
    EXPECT_EQ(mem.read_cstr(mem.read_u32(o_name)), std::string("track.bin"));
    EXPECT_EQ(mem.read_u32(o_comment), src + 25);
    EXPECT_EQ(mem.read_cstr(mem.read_u32(o_comment)), std::string("comment"));
    EXPECT_EQ(mem.read_u16(o_crc), 0x1ad4u); // header CRC16 before the data
    EXPECT_EQ(mem.read_u32(o_data), src + 35);

    // Minimal gzip (no optional fields): absent fields are zeroed.
    constexpr std::array<uint8_t, 38> plain_gzip = {
        0x1f,0x8b,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x03,
        0xcb,0x48,0xcd,0xc9,0xc9,0x57,0x08,0x08,0x0e,0x50,0x48,0xce,0xcf,0x2d,
        0x28,0x4a,0x2d,0x2e,0xce,0xcc,0xcf,0x53,0x54,0xc8,0x18,0xec,0xc2,0x00
    };
    mem.write_block(src, plain_gzip.data(), plain_gzip.size());
    zero_outs();
    EXPECT_EQ(call_stack("sceGzipGetInfo", src, o_extra, o_name, o_comment, o_crc, o_data), 0u);
    EXPECT_EQ(mem.read_u32(o_extra), 0u);
    EXPECT_EQ(mem.read_u32(o_name), 0u);
    EXPECT_EQ(mem.read_u32(o_comment), 0u);
    EXPECT_EQ(mem.read_u16(o_crc), 0u);
    EXPECT_EQ(mem.read_u32(o_data), src + 10);

    // Gzip error paths: bad source pointer, bad header, bad out pointer.
    zero_outs();
    EXPECT_EQ(call_stack("sceGzipGetInfo", 0, o_extra, o_name, o_comment, o_crc, o_data), 0x80000103u);
    EXPECT_EQ(mem.read_u32(o_name), 0xdeadbeefu); // nothing written on error
    mem.write_block(src, zlib.data(), zlib.size());
    EXPECT_EQ(call_stack("sceGzipGetInfo", src, o_extra, o_name, o_comment, o_crc, o_data), 0x80000108u);
    EXPECT_EQ(mem.read_u32(o_name), 0xdeadbeefu);
    mem.write_block(src, gzip.data(), gzip.size());
    EXPECT_EQ(call_stack("sceGzipGetInfo", src, 0x0c000000u, o_name, o_comment, o_crc, o_data), 0x80000103u);
    // NULL out-pointers are skipped, not errors.
    EXPECT_EQ(call_stack("sceGzipGetInfo", src, 0, 0, 0, 0, 0), 0u);

    // The kernel's own version clears first, and points to the length of the extra field (uOFW utils.c).
    const auto kernel_info = [&](uint32_t from) {
        const std::array<uint32_t, 6> args{from, o_extra, o_name, o_comment, o_crc, o_data};
        for (size_t i = 0; i < args.size(); ++i) ctx.r[4 + i] = args[i];
        nids.lookup("UtilsForKernel", 0xB0E9C31Fu)->handler(&ctx);
        return ctx.r[2];
    };
    zero_outs();
    EXPECT_EQ(kernel_info(src), 0u);
    EXPECT_EQ(mem.read_u32(o_extra), src + 10);
    EXPECT_EQ(mem.read_u32(o_name), src + 15);
    EXPECT_EQ(mem.read_u32(o_data), src + 35);
    zero_outs();
    EXPECT_EQ(kernel_info(src + 1), 0x80000108u);
    EXPECT_EQ(mem.read_u32(o_name), 0u);

    // Zlib header queries.
    mem.write_block(src, zlib.data(), zlib.size());
    zero_outs();
    EXPECT_EQ(call_stack("sceZlibGetInfo", src, o_cmf, o_flg, o_dictid, o_data, 0), 0u);
    EXPECT_EQ(mem.read_u8(o_cmf), 0x78u);
    EXPECT_EQ(mem.read_u8(o_flg), 0x9cu);
    EXPECT_EQ(mem.read_u32(o_dictid), 0u);
    EXPECT_EQ(mem.read_u32(o_data), src + 2);

    // FDICT header: 0x7820 is checksum-valid with the dictionary flag set.
    constexpr std::array<uint8_t, 34> zlib_dict = {
        0x78,0x20,0x12,0x34,0x56,0x78,
        0xcb,0x48,0xcd,0xc9,0xc9,0x57,0x08,0x08,0x0e,0x50,0x48,0xce,0xcf,0x2d,
        0x28,0x4a,0x2d,0x2e,0xce,0xcc,0xcf,0x53,0x54,0xc8,0x18,0xec,0xc2,0x00
    };
    mem.write_block(src, zlib_dict.data(), zlib_dict.size());
    zero_outs();
    EXPECT_EQ(call_stack("sceZlibGetInfo", src, o_cmf, o_flg, o_dictid, o_data, 0), 0u);
    EXPECT_EQ(mem.read_u8(o_cmf), 0x78u);
    EXPECT_EQ(mem.read_u8(o_flg), 0x20u);
    EXPECT_EQ(mem.read_u32(o_dictid), 0x12345678u);
    EXPECT_EQ(mem.read_u32(o_data), src + 6);

    // Zlib error paths.
    mem.write_block(src, raw.data(), raw.size());
    EXPECT_EQ(call_stack("sceZlibGetInfo", src, o_cmf, o_flg, o_dictid, o_data, 0), 0x80000108u);
    EXPECT_EQ(call_stack("sceZlibGetInfo", 0, o_cmf, o_flg, o_dictid, o_data, 0), 0x80000103u);
    mem.write_block(src, zlib.data(), zlib.size());
    EXPECT_EQ(call_stack("sceZlibGetInfo", src, o_cmf, 0x0c000000u, o_dictid, o_data, 0), 0x80000103u);
    EXPECT_EQ(call_stack("sceZlibGetInfo", src, 0, 0, 0, 0, 0), 0u);
}

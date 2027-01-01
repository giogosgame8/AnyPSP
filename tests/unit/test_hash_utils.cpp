#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <string>
#include <vector>

void run_hash_utility_tests() {
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    ctx.mem = &mem;
    constexpr uint32_t state = 0x08900000, copy = state + 0x100;
    constexpr uint32_t digest = state + 0x200, data = 0x08A00000;
    auto call = [&](const char* lib, const char* name, uint32_t a, uint32_t b = 0, uint32_t c = 0) {
        const auto* entry = nids.lookup(lib, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->implemented && entry->handler);
        if (!entry || !entry->handler) return 0xFFFFFFFFu;
        ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = c;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    auto hex = [&](uint32_t addr, size_t size) {
        const char* digits = "0123456789abcdef";
        std::string result;
        for (size_t i = 0; i < size; ++i) {
            uint8_t v = mem.read_u8(addr + static_cast<uint32_t>(i));
            result += digits[v >> 4]; result += digits[v & 15];
        }
        return result;
    };
    mem.write_block(data, "abc", 3);
    struct Algorithm { const char* name; size_t size; const char* abc; const char* million; };
    for (const auto& alg : {
        Algorithm{"Md5", 16, "900150983cd24fb0d6963f7d28e17f72", "7707d6ae4e027c70eea2a935c2296f21"},
        Algorithm{"Sha1", 20, "a9993e364706816aba3e25717850c26c9cd0d89d", "34aa973cd4c4daa4f61eeb2bdbad27316534016f"}
    }) {
        const std::string base = std::string("sceKernelUtils") + alg.name;
        const std::string one = base + "Digest", init = base + "BlockInit";
        const std::string update = base + "BlockUpdate", result = base + "BlockResult";
        mem.write_block(data, "abc", 3);
        EXPECT_EQ(call("UtilsForUser", one.c_str(), data, 3, digest), 0u);
        EXPECT_EQ(hex(digest, alg.size), std::string(alg.abc));
        EXPECT_EQ(call("UtilsForKernel", init.c_str(), state), 0u);
        EXPECT_EQ(call("UtilsForUser", update.c_str(), state, data, 1), 0u);
        std::vector<uint8_t> context(96);
        mem.read_block(state, context.data(), context.size());
        mem.write_block(copy, context.data(), context.size());
        EXPECT_EQ(call("UtilsForKernel", update.c_str(), copy, data + 1, 2), 0u);
        EXPECT_EQ(call("UtilsForUser", result.c_str(), copy, digest), 0u);
        EXPECT_EQ(hex(digest, alg.size), std::string(alg.abc));
        EXPECT_TRUE(call("UtilsForUser", update.c_str(), copy, data, 1) >= 0x80000000u);
        EXPECT_EQ(call("UtilsForKernel", update.c_str(), state, data + 1, 2), 0u);
        EXPECT_EQ(call("UtilsForKernel", result.c_str(), state, digest), 0u);
        EXPECT_EQ(hex(digest, alg.size), std::string(alg.abc));
        std::vector<uint8_t> million(1000000, 'a');
        mem.write_block(data, million.data(), million.size());
        EXPECT_EQ(call("UtilsForKernel", one.c_str(), data, 1000000, digest), 0u);
        EXPECT_EQ(hex(digest, alg.size), std::string(alg.million));
        EXPECT_EQ(call("UtilsForUser", init.c_str(), state), 0u);
        EXPECT_EQ(call("UtilsForUser", update.c_str(), state, data, 63), 0u);
        EXPECT_EQ(call("UtilsForKernel", update.c_str(), state, data + 63, 999937), 0u);
        EXPECT_EQ(call("UtilsForUser", result.c_str(), state, digest), 0u);
        EXPECT_EQ(hex(digest, alg.size), std::string(alg.million));
        EXPECT_EQ(call("UtilsForUser", one.c_str(), 0, 0, digest), 0u);
        EXPECT_TRUE(call("UtilsForUser", one.c_str(), 0, 1, digest) >= 0x80000000u);
    }
    mem.write_block(data, "abc", 3);
    EXPECT_EQ(call("sceSha1", "sceSha1Digest", data, 3, digest), 0u);
    EXPECT_EQ(hex(digest, 20), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    // Recorded on a PSP: what stays in a context after 64 and 5 bytes.
    for (const bool md5 : {true, false}) {
        const std::string name = md5 ? "sceKernelUtilsMd5Block" : "sceKernelUtilsSha1Block";
        const std::vector<uint8_t> poison(96, 0xCC);
        mem.write_block(state, poison.data(), poison.size());
        EXPECT_EQ(call("UtilsForUser", (name + "Init").c_str(), state), 0u);
        EXPECT_EQ(mem.read_u32(state + 16), md5 ? 0xCCCCCCCCu : 0xC3D2E1F0u);
        EXPECT_EQ(mem.read_u32(state + 20), 0u);
        EXPECT_EQ(mem.read_u32(state + 32), 0xCCCCCCCCu);
        EXPECT_EQ(call("UtilsForUser", (name + "Update").c_str(), state, data, 64), 0u);
        EXPECT_EQ(mem.read_u32(state + 92), md5 ? mem.read_u32(data + 60) : 0xCCCCCCCCu);
        EXPECT_EQ(call("UtilsForUser", (name + "Update").c_str(), state, data, 5), 0u);
        EXPECT_EQ(mem.read_u32(state + 20), 5u);
        EXPECT_EQ(mem.read_u32(state + 24), 69u);
        EXPECT_EQ(mem.read_u32(state + 32), mem.read_u32(data));
        EXPECT_EQ(mem.read_u32(state + 40), md5 ? mem.read_u32(data + 8) : 0xCCCCCCCCu);
    }
    EXPECT_EQ(call("sceSha1", "sceSha1BlockInit", state), 0u);
    EXPECT_EQ(call("sceSha1", "sceSha1BlockUpdate", state, data, 3), 0u);
    EXPECT_EQ(call("sceSha1", "sceSha1BlockResult", state, digest), 0u);
    EXPECT_EQ(hex(digest, 20), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    EXPECT_EQ(call("sceMd5", "sceMd5Digest", data, 3, digest), 0u);
    EXPECT_EQ(hex(digest, 16), std::string("900150983cd24fb0d6963f7d28e17f72"));
    EXPECT_EQ(call("sceSha256", "sceSha256Digest", 0, 0, digest), 0u);
    EXPECT_EQ(hex(digest, 32), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    EXPECT_EQ(call("sceSha256", "sceSha256Digest", data, 3, digest), 0u);
    EXPECT_EQ(hex(digest, 32), std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    EXPECT_TRUE(call("sceSha256", "sceSha256Digest", 0, 1, digest) >= 0x80000000u);
    EXPECT_TRUE(call("sceSha256", "sceSha256Digest", data, 3, 0) >= 0x80000000u);
    std::vector<uint8_t> million(1000000, 'a');
    mem.write_block(data, million.data(), million.size());
    EXPECT_EQ(call("sceSha256", "sceSha256Digest", data, 1000000, digest), 0u);
    EXPECT_EQ(hex(digest, 32), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    mem.write_block(data, "Wikipedia", 9);
    EXPECT_EQ(call("sceAdler", "sceAdler32", 1, data, 9), 0x11e60398u);
    const uint32_t partial = call("sceAdler", "sceAdler32", 1, data, 4);
    EXPECT_EQ(call("sceAdler", "sceAdler32", partial, data + 4, 5), 0x11e60398u);
    EXPECT_EQ(call("sceAdler", "sceAdler32", 1, 0, 1), 0u);
}

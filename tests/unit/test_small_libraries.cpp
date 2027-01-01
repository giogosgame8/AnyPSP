// sceHeap, checks of sceCcc, and other small libraries, called as a program calls them.
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>

namespace {

struct Program {
    anypsp::nid::NidRegistry nids;
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;

    Program() { ctx.mem = &mem; }

    uint32_t call(const char* library, const std::string& name, std::initializer_list<uint32_t> arguments) {
        std::copy(arguments.begin(), arguments.end(), ctx.r.begin() + 4);
        const auto* entry = nids.lookup(library, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry != nullptr);
        if (!entry) return 0xDEADBEEFu;
        entry->handler(&ctx);
        return ctx.r[2];
    }
};

void heap_tests() {
    constexpr uint32_t kName = 0x08900000, kOptions = 0x08900020, kInfo = 0x08900040;
    Program program;
    anypsp::prx::register_sce_heap(program.nids);
    anypsp::prx::sysmem::reset(0x08910000);
    const auto call = [&](const char* name, std::initializer_list<uint32_t> arguments) {
        return program.call("sceHeap", name, arguments);
    };
    program.mem.write_block(kName, "heap", 5);
    const uint32_t before = anypsp::prx::sysmem::total_free(2);
    const uint32_t heap = call("sceHeapCreateHeap", {kName, 0x1000, 0, 0});
    EXPECT_TRUE(heap != 0);
    EXPECT_EQ(before - anypsp::prx::sysmem::total_free(2), 0x1000u);
    const uint32_t empty = call("sceHeapGetTotalFreeSize", {heap});

    const uint32_t first = call("sceHeapAllocHeapMemory", {heap, 100});
    const uint32_t second = call("sceHeapAllocHeapMemory", {heap, 100});
    EXPECT_TRUE(first > heap && second >= first + 100 && second + 100 <= heap + 0x1000);
    EXPECT_EQ(call("sceHeapIsAllocatedHeapMemory", {heap, second}), 1u);
    EXPECT_EQ(call("sceHeapIsAllocatedHeapMemory", {heap, second + 8}), 0u);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 0x1000}), 0u);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 0xFFFFFFFFu}), 0u);

    program.mem.write_u32(kOptions, 8);
    program.mem.write_u32(kOptions + 4, 256);
    const uint32_t aligned = call("sceHeapAllocHeapMemoryWithOption", {heap, 16, kOptions});
    EXPECT_TRUE(aligned != 0 && aligned % 256 == 0);

    // The contents move along, and the old place is free for the next block.
    program.mem.write_u32(first + 96, 0x12345678);
    const uint32_t moved = call("sceHeapReallocHeapMemory", {heap, first, 200});
    EXPECT_TRUE(moved != 0 && moved != first);
    EXPECT_EQ(program.mem.read_u32(moved + 96), 0x12345678u);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 100}), first);
    EXPECT_EQ(call("sceHeapReallocHeapMemory", {heap, first + 4, 200}), 0u);

    EXPECT_EQ(call("sceHeapGetMallinfo", {heap, kInfo}), 0u);
    EXPECT_EQ(program.mem.read_u32(kInfo + 28) + program.mem.read_u32(kInfo + 32), program.mem.read_u32(kInfo));
    for (const uint32_t block : {first, second, aligned, moved}) EXPECT_EQ(call("sceHeapFreeHeapMemory", {heap, block}), 0u);
    EXPECT_TRUE(call("sceHeapFreeHeapMemory", {heap, moved}) >= 0x80000000u);
    EXPECT_EQ(call("sceHeapGetTotalFreeSize", {heap}), empty);
    EXPECT_EQ(call("sceHeapDeleteHeap", {heap}), 0u);
    EXPECT_EQ(anypsp::prx::sysmem::total_free(2), before);
    EXPECT_EQ(call("sceHeapAllocHeapMemory", {heap, 8}), 0u);

    // A heap that may grow takes more memory from the system and gives it all back.
    const uint32_t growing = call("sceHeapCreateHeap", {kName, 0x1000, 0x4000, 0});
    EXPECT_TRUE(call("sceHeapAllocHeapMemory", {growing, 0x8000}) != 0);
    EXPECT_EQ(call("sceHeapDeleteHeap", {growing}), 0u);
    EXPECT_EQ(anypsp::prx::sysmem::total_free(2), before);
}

void character_tests() {
    Program program;
    anypsp::prx::register_all_prx_modules(program.nids);
    const auto valid = [&](const char* name, uint32_t c) { return program.call("sceCcc", name, {c}); };
    EXPECT_EQ(valid("sceCccIsValidSJIS", 0x82A0), 1u); // hiragana A
    EXPECT_EQ(valid("sceCccIsValidSJIS", 0xB1), 1u);   // half-width katakana A
    EXPECT_EQ(valid("sceCccIsValidSJIS", 0x827F), 0u);
    EXPECT_EQ(valid("sceCccIsValidJIS", 0x2422), 1u);
    EXPECT_EQ(valid("sceCccIsValidJIS", 0x2480), 0u);
    EXPECT_EQ(valid("sceCccIsValidUCS2", 0x3042), 1u);
    EXPECT_EQ(valid("sceCccIsValidUCS2", 0x1F600), 0u);
    EXPECT_EQ(valid("sceCccIsValidUCS4", 0x1F600), 1u);
    EXPECT_EQ(valid("sceCccIsValidUnicode", 0xD800), 0u);

    // Later catalogs of simple answers must not replace the working functions.
    constexpr uint32_t kCharging = 0x08900000, kStatus = 0x08900004;
    program.mem.write_u32(kStatus, 0xFFFFFFFF);
    program.call("sceImpose", "sceImposeGetBatteryIconStatus", {kCharging, kStatus});
    EXPECT_TRUE(program.mem.read_u32(kStatus) != 0xFFFFFFFFu);
}

void surround_tests() {
    constexpr uint32_t kList = 0x08900000, kLeft = 0x08900100, kRight = 0x08900200, kOut = 0x08900300;
    Program program;
    anypsp::prx::register_all_prx_modules(program.nids);
    const int16_t first[] = {1000, -1001, 32767, -32768}, second[] = {500, 1, 32767, -32768};
    program.mem.write_block(kLeft, first, sizeof first);
    program.mem.write_block(kRight, second, sizeof second);
    for (uint32_t i = 0; i < 4u; ++i) program.mem.write_u32(kList + i * 4u, i < 2u ? kLeft + i * 0x100u : 0u);
    const auto mixed = [&](uint32_t sounds, uint32_t samples) {
        program.ctx.r[8] = kOut;
        EXPECT_EQ(program.call("sceP3da", "sceP3daBridgeCore", {0u, sounds, samples, kList}), 0u);
        std::vector<int16_t> out(samples * 2u);
        program.mem.read_block(kOut, out.data(), out.size() * 2u);
        return out;
    };
    EXPECT_TRUE(mixed(2u, 4u) == (std::vector<int16_t>{750, 750, -501, -501, 32766, 32766, -32768, -32768}));
    EXPECT_TRUE(mixed(4u, 2u) == (std::vector<int16_t>{375, 375, -251, -251})); // a place in the list may be empty
}

void works(anypsp::CpuContext*) {}
void says_fine(anypsp::CpuContext* ctx) { ctx->r[2] = 0; }

/// A function that works for programs or under another number has to work everywhere under its name.
void finish_by_name_tests() {
    anypsp::nid::NidRegistry nids;
    nids.stands_for_missing(&says_fine);
    nids.register_handler("sceThing", 1u, "sceThingRead", &works, true);
    nids.register_handler("sceThing_driver", 2u, "sceThingRead", &says_fine, true);
    nids.register_handler("sceThing_driver", 3u, "sceThingRead", &says_fine, false);
    nids.register_handler("sceThing_driver", 4u, "sceThingWrite", &says_fine, true);
    nids.register_handler("sceOther", 5u, "sceThingRead", &says_fine, true);
    EXPECT_EQ(nids.finish_by_name(), 2u);
    EXPECT_TRUE(nids.lookup("sceThing_driver", 2u)->handler == &works && nids.lookup("sceThing_driver", 3u)->handler == &works);
    EXPECT_TRUE(nids.lookup("sceThing_driver", 3u)->implemented);
    EXPECT_TRUE(nids.lookup("sceThing_driver", 4u)->handler == &says_fine && nids.lookup("sceOther", 5u)->handler == &says_fine);

    // Working functions that a list of simple answers used to hide.
    anypsp::nid::NidRegistry all;
    anypsp::prx::register_all_prx_modules(all);
    for (const auto& [library, nid] : {std::pair{"sceDisplay", 0x31C4BAA8u}, {"scePower", 0x3951AF53u}, {"scePower_driver", 0x3951AF53u},
                                       {"sceNetAdhocctl_lib", 0xF8BABD85u}, {"sceNetAdhocctl_lib", 0x1C679240u}}) {
        const auto* entry = all.lookup(library, nid);
        EXPECT_TRUE(entry && entry->implemented && !all.is_stand_in(entry->handler));
    }
}

} // namespace

void run_small_library_tests() {
    surround_tests();
    finish_by_name_tests();
    heap_tests();
    character_tests();
}

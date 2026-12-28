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

} // namespace

void run_small_library_tests() {
    heap_tests();
    character_tests();
}

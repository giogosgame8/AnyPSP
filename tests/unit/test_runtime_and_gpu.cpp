#include "gpu/ge_parser.hpp"
#include "libs/nid/nid_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/diagnostics.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/interpreter.hpp"
#include "unit/test_framework.hpp"

#include <vector>

void run_runtime_and_gpu_tests() {
    anypsp::GuestMemory mem;
    mem.write_u32(0x08900000u, 0xCAFEBABEu);
    EXPECT_EQ(mem.read_u32(0x08900000u), 0xCAFEBABEu);
    // Uncached mirror mask (0x48900000 -> 0x08900000)
    EXPECT_EQ(mem.read_u32(0x48900000u), 0xCAFEBABEu);

    // Scratchpad & VRAM
    mem.write_u16(0x00010010u, 0x1234u);
    EXPECT_EQ(mem.read_u16(0x00010010u), 0x1234u);
    mem.write_u8(0x04000005u, 0xABu);
    EXPECT_EQ(mem.read_u8(0x04000005u), 0xABu);

    // Out-of-bounds throws MemoryAccessError
    bool threw = false;
    try {
        (void)mem.read_u32(0x12345678u);
    } catch (const anypsp::MemoryAccessError&) {
        threw = true;
    }
    EXPECT_TRUE(threw);

    // Fallback interpreter test:
    //   addiu $t0, $zero, 10
    //   addiu $t1, $zero, 32
    //   addu  $v0, $t0, $t1
    //   jr    $ra
    //   nop
    const uint32_t code[] = {
        0x2408000Au,
        0x24090020u,
        0x01091021u,
        0x03E00008u,
        0x00000000u,
    };
    mem.write_block(0x08901000u, code, sizeof(code));

    anypsp::CpuContext ctx;
    anypsp::DiagnosticsReporter diag;
    ctx.mem = &mem;
    ctx.diagnostics = &diag;
    ctx.r[31] = 0xDEADBEE0u;
    anypsp::run_interpreter(&ctx, 0x08901000u);
    EXPECT_EQ(ctx.r[2], 42u);

    // Diagnostics report JSON
    diag.record_missing_nid(ctx, "sceTest", 0x11223344u, "sceTestMissing", "missing");
    const auto json = diag.to_json();
    EXPECT_TRUE(json.find("\"kind\": \"missing_nid\"") != std::string::npos);
    EXPECT_TRUE(json.find("0x11223344") != std::string::npos);

    // GE Display List parser test
    const std::vector<uint32_t> dl = {
        0x00000000u, // NOP
        0x01000100u, // VADDR = 0x100
        0x04030006u, // PRIM type=3 (TRIANGLES), count=6
        0x0F000000u, // FINISH
        0x0C000000u, // END
    };
    mem.write_block(0x08902000u, dl.data(), dl.size() * sizeof(uint32_t));

    anypsp::gpu::RecordingGeBackend backend;
    const auto st = anypsp::gpu::parse_ge_display_list(
        0x08902000u, 0, [&](uint32_t addr) { return mem.read_u32(addr); }, backend);
    EXPECT_TRUE(st.finished);
    EXPECT_EQ(st.commands_executed, 5u);
    EXPECT_EQ(backend.prims.size(), static_cast<size_t>(1));
    EXPECT_EQ(backend.prims[0].prim_type, 3u);
    EXPECT_EQ(backend.prims[0].vertex_count, 6u);
    EXPECT_EQ(backend.prims[0].vaddr, 0x100u);
    EXPECT_EQ(backend.finish_count, 1u);
}

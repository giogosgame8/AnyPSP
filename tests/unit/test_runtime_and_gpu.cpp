#include "libs/prx/sceMpeg/video_output.hpp"
#include "audio/music_visualizer.hpp"
#include "gpu/ge_parser.hpp"
#include "gpu/software_rasterizer.hpp"
#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceAudio/sce_audio.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "runtime/win32_window.hpp"
#include "libs/prx/sceGe/sce_ge.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "loader/elf_loader.hpp"
#include "loader/packed_relocations.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/diagnostics.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"
#include "runtime/interpreter.hpp"
#include "runtime/run_report.hpp"
#include "runtime/scheduler.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

/// What `--report` writes about a program that stopped with an error.
void run_report_error_tests() {
    const anypsp::nid::NidRegistry nids;
    const anypsp::DispatchTable dispatch;
    anypsp::RunReport report("", nids, dispatch);
    EXPECT_TRUE(report.to_json().find("\"status\": \"ok\"") != std::string::npos);
    anypsp::CpuContext ctx;
    ctx.pc = 0x08804100u;
    try {
        ctx.report_missing_nid("sceExample", 0x12345678u, "");
    } catch (const std::exception& error) {
        report.set_error(ctx, error);
    }
    anypsp::count_ignored_ge_command(0x25);
    const std::string text = report.to_json();
    for (const char* part : {"\"kind\": \"missing_nid\"", "\"nid\": \"0x12345678\"", "\"pc\": \"0x08804100\"",
                             "\"functions\": [", "{\"command\": 37, \"count\": "}) {
        EXPECT_TRUE(text.find(part) != std::string::npos);
    }
    EXPECT_EQ(std::count(text.begin(), text.end(), '{'), std::count(text.begin(), text.end(), '}'));
    report.set_error(ctx, anypsp::MemoryAccessError(0u, "no memory"));
    EXPECT_TRUE(report.to_json().find("\"kind\": \"bad_memory_access\"") != std::string::npos);
}

void run_runtime_and_gpu_tests() {
    run_report_error_tests();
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

    // SoftwareGeBackend framebuffer + CLUT + unswizzle tests
    anypsp::gpu::SoftwareGeBackend sw(64, 32);
    sw.clear(0xFF0000FFu);
    sw.fill_rect(10, 5, 20, 15, 0x00FF00FFu);
    EXPECT_EQ(sw.get_pixel(0, 0), 0xFF0000FFu);
    EXPECT_EQ(sw.get_pixel(12, 8), 0x00FF00FFu);

    uint32_t clut16[16]{};
    clut16[2] = 0x11223344u;
    clut16[5] = 0x55667788u;
    const uint8_t t4_idx[] = {0x52u}; // low nibble=2, high nibble=5
    const auto t4_rgba = anypsp::gpu::decode_clut_t4(t4_idx, 2, 1, clut16);
    EXPECT_EQ(t4_rgba[0], 0x11223344u);
    EXPECT_EQ(t4_rgba[1], 0x55667788u);

    std::vector<uint8_t> swz(128, 0);
    for (uint32_t i = 0; i < 128; ++i) swz[i] = static_cast<uint8_t>(i);
    const auto lin = anypsp::gpu::unswizzle_16x8(swz.data(), 16, 8);
    EXPECT_EQ(lin[0], 0u);
    EXPECT_EQ(lin[16], 16u);
    EXPECT_EQ(lin[127], 127u);

    // VFPU vzero.s / vone.s / vadd.s execution
    ctx.vf.fill(0.0f);
    // vone.s S000 (0xD0070000), vadd.s S010, S000, S000 (opcode=0x18, sub=0, vd=0x04, vs=0x00, vt=0x00)
    anypsp::interpret_one(&ctx, 0xD0070000u, 0x08903000u);
    anypsp::interpret_one(&ctx, 0x60000004u, 0x08903004u);
    EXPECT_EQ(ctx.vf[0], 1.0f);
    EXPECT_EQ(ctx.vf[16], 2.0f);

    // MIPS atomic ll (0x30) / sc (0x38) interpreter semantics
    {
        ctx.ll_bit = false;
        ctx.r[9] = 0x08904000u; // $t1 base
        mem.write_u32(0x08904010u, 0x12345678u);
        ctx.r[8] = 0xFFFFFFFFu; // $t0
        anypsp::interpret_one(&ctx, 0xC1280010u, 0x08903100u); // ll $t0, 16($t1)
        EXPECT_EQ(ctx.r[8], 0x12345678u);
        EXPECT_TRUE(ctx.ll_bit);

        // sc after ll succeeds: stores rt and sets rt = 1. Only an exception clears the link bit.
        ctx.r[8] = 0xAABBCCDDu;
        anypsp::interpret_one(&ctx, 0xE1280010u, 0x08903104u); // sc $t0, 16($t1)
        EXPECT_EQ(ctx.r[8], 1u);
        EXPECT_EQ(mem.read_u32(0x08904010u), 0xAABBCCDDu);
        EXPECT_TRUE(ctx.ll_bit);

        // sc after an exception fails: rt = 0, memory untouched
        ctx.ll_bit = false;
        ctx.r[8] = 0x55AA55AAu;
        anypsp::interpret_one(&ctx, 0xE1280010u, 0x08903108u); // sc $t0, 16($t1)
        EXPECT_EQ(ctx.r[8], 0u);
        EXPECT_EQ(mem.read_u32(0x08904010u), 0xAABBCCDDu);
        EXPECT_TRUE(!ctx.ll_bit);

        // Negative offset: $t1 = 0x08904014, ll/sc $t0, -4($t1) target 0x08904010
        ctx.r[9] = 0x08904014u;
        mem.write_u32(0x08904010u, 0x0BADF00Du);
        anypsp::interpret_one(&ctx, 0xC128FFFCu, 0x0890310Cu); // ll $t0, -4($t1)
        EXPECT_EQ(ctx.r[8], 0x0BADF00Du);
        EXPECT_TRUE(ctx.ll_bit);
        ctx.r[8] = 0x01020304u;
        anypsp::interpret_one(&ctx, 0xE128FFFCu, 0x08903110u); // sc $t0, -4($t1)
        EXPECT_EQ(ctx.r[8], 1u);
        EXPECT_EQ(mem.read_u32(0x08904010u), 0x01020304u);
    }

    // VFPU lv.s (0x32) and svl.q / svr.q (0x3D) interpreter semantics
    {
        ctx.r[9] = 0x08904100u; // $t1 base
        ctx.vf.fill(0.0f);
        mem.write_u32(0x08904110u, 0x40600000u); // 3.5f
        // lv.s S111 (vt=0x25), 16($t1): matrix 1, column 1, row 1 -> vf[1*16 + 1*4 + 1] = vf[21]
        anypsp::interpret_one(&ctx, 0xC9250011u, 0x08903120u);
        EXPECT_EQ(ctx.vf[21], 3.5f);
        EXPECT_EQ(ctx.vf[20], 0.0f);
        EXPECT_EQ(ctx.vf[0], 0.0f);

        // lv.s S000, -8($t1): vt=0 -> vf[0]
        mem.write_u32(0x089040F8u, 0xC0200000u); // -2.5f
        anypsp::interpret_one(&ctx, 0xC920FFF8u, 0x08903124u);
        EXPECT_EQ(ctx.vf[0], -2.5f);
        EXPECT_EQ(ctx.vf[21], 3.5f);

        // svr.q at unaligned word offset 1 inside the 16-byte quad.
        // C000 -> lanes vf[0..3]; raw bit 1 set selects svr.q.
        // $t1 = 0x08904200, offset 4 -> address 0x08904204; writes words 1..3 only.
        ctx.vf.fill(0.0f);
        for (int i = 0; i < 4; ++i) ctx.vf[i] = static_cast<float>(i + 1);
        mem.write_u32(0x08904200u, 0xDEADBEEFu);
        mem.write_u32(0x08904204u, 0xDEADBEEFu);
        mem.write_u32(0x08904208u, 0xDEADBEEFu);
        mem.write_u32(0x0890420Cu, 0xDEADBEEFu);
        ctx.r[9] = 0x08904200u;
        anypsp::interpret_one(&ctx, 0xF5200006u, 0x08903130u); // svr.q C000, 4($t1)
        EXPECT_EQ(mem.read_u32(0x08904200u), 0xDEADBEEFu);     // word 0 untouched
        EXPECT_EQ(mem.read_u32(0x08904204u), 0x3F800000u);     // lane 0 = 1.0f
        EXPECT_EQ(mem.read_u32(0x08904208u), 0x40000000u);     // lane 1 = 2.0f
        EXPECT_EQ(mem.read_u32(0x0890420Cu), 0x40400000u);     // lane 2 = 3.0f

        // svl.q at word offset 1: C000 -> lanes vf[0..3];
        // raw bit 1 clear selects svl.q and writes words 0..1 only.
        ctx.vf.fill(0.0f);
        for (int i = 0; i < 4; ++i) ctx.vf[i] = 10.0f * static_cast<float>(i + 1);
        mem.write_u32(0x08904300u, 0xDEADBEEFu);
        mem.write_u32(0x08904304u, 0xDEADBEEFu);
        mem.write_u32(0x08904308u, 0xDEADBEEFu);
        mem.write_u32(0x0890430Cu, 0xDEADBEEFu);
        ctx.r[9] = 0x08904300u;
        anypsp::interpret_one(&ctx, 0xF5200004u, 0x08903134u); // svl.q C000, 4($t1)
        EXPECT_EQ(mem.read_u32(0x08904300u), 0x41F00000u);     // lane 2 = 30.0f
        EXPECT_EQ(mem.read_u32(0x08904304u), 0x42200000u);     // lane 3 = 40.0f
        EXPECT_EQ(mem.read_u32(0x08904308u), 0xDEADBEEFu);     // word 2 untouched
        EXPECT_EQ(mem.read_u32(0x0890430Cu), 0xDEADBEEFu);     // word 3 untouched
    }

    // PRX registry + sceRtc + sceKernel + sandboxed sceIo VFS
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    const auto* rtc_res = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcGetTickResolution"));
    EXPECT_TRUE(rtc_res != nullptr && rtc_res->implemented);
    ctx.nids = &nids;
    rtc_res->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 1000000u);

    // Alloc partition memory
    const auto* alloc_fn =
        nids.lookup("SysMemUserForUser", anypsp::nid::compute_nid("sceKernelAllocPartitionMemory"));
    const auto* head_fn =
        nids.lookup("SysMemUserForUser", anypsp::nid::compute_nid("sceKernelGetBlockHeadAddr"));
    EXPECT_TRUE(alloc_fn != nullptr && head_fn != nullptr);
    const char block_name[] = "block";
    mem.write_block(0x08904300u, block_name, sizeof(block_name));
    ctx.r[4] = 2u;
    ctx.r[5] = 0x08904300u;
    ctx.r[6] = 0u;
    ctx.r[7] = 256;
    alloc_fn->handler(&ctx);
    const uint32_t blk_id = ctx.r[2];
    ctx.r[4] = blk_id;
    head_fn->handler(&ctx);
    EXPECT_TRUE(ctx.r[2] >= 0x08800000u);

    // Sandboxed sceIo VFS roundtrip
    namespace fs = std::filesystem;
    const fs::path tmp_vfs = fs::temp_directory_path() / "anypsp_vfs_test";
    fs::remove_all(tmp_vfs);
    anypsp::prx::set_vfs_root(tmp_vfs.string());
    // RTC conversion preserves fractional ticks across the host timezone.
    {
        const auto* to_local = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcConvertUtcToLocalTime"));
        const auto* to_utc = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcConvertLocalTimeToUTC"));
        EXPECT_TRUE(to_local && to_utc);
        if (to_local && to_utc) {
            constexpr uint32_t utc = 0x08911600u, local = 0x08911610u, back = 0x08911620u;
            constexpr uint64_t tick = 62135596800000000ULL + 1579089600ULL * 1000000ULL + 123456ULL;
            mem.write_u32(utc, static_cast<uint32_t>(tick));
            mem.write_u32(utc + 4, static_cast<uint32_t>(tick >> 32));
            ctx.r[4] = utc; ctx.r[5] = local; to_local->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = local; ctx.r[5] = back; to_utc->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            EXPECT_EQ(mem.read_u32(back), mem.read_u32(utc));
            EXPECT_EQ(mem.read_u32(back + 4), mem.read_u32(utc + 4));
            ctx.r[4] = 0; ctx.r[5] = local; to_local->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x80251001u);
        }
    }
    // MPEG container queries, context lifetime, and ring-buffer callbacks.
    {
        auto mpeg = [&](const char* name) { return nids.lookup("sceMpeg", anypsp::nid::compute_nid(name)); };
        auto invoke = [&](const char* name) {
            const auto* entry = mpeg(name);
            EXPECT_TRUE(entry && entry->handler);
            if (entry && entry->handler) entry->handler(&ctx);
        };
        constexpr uint32_t ring = 0x08911000u, handle = 0x08911100u, header = 0x08911200u;
        constexpr uint32_t out = 0x08911300u, callback = 0x08911500u;
        constexpr uint32_t data = 0x08912000u, context_data = 0x08A00000u;
        anypsp::DispatchTable dispatch;
        dispatch.register_function(callback, [](anypsp::CpuContext* c) {
            c->mem->write_u32(c->r[4], c->r[6]);
            c->r[2] = c->r[5];
        });
        auto* old_dispatch = ctx.dispatch_table;
        ctx.dispatch_table = &dispatch;
        ctx.r[29] = 0x08B00000u;
        ctx.r[8] = callback; ctx.r[9] = 0x1234u;
        ctx.r[4] = ring; ctx.r[5] = 3; ctx.r[6] = data; ctx.r[7] = 3 * 2152;
        invoke("sceMpegRingbufferConstruct"); EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = handle; ctx.r[5] = context_data; ctx.r[6] = 0x10000; ctx.r[7] = ring;
        invoke("sceMpegCreate"); EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(mem.read_u32(handle), context_data);
        ctx.r[4] = ring; ctx.r[5] = 2; ctx.r[6] = 3;
        invoke("sceMpegRingbufferPut"); EXPECT_EQ(ctx.r[2], 2u);
        EXPECT_EQ(mem.read_u32(data), 0x1234u);
        ctx.r[4] = ring; invoke("sceMpegRingbufferAvailableSize"); EXPECT_EQ(ctx.r[2], 1u);
        const uint8_t psmf[] = {'P','S','M','F','0','0','1','5', 0,0,8,0, 0,0,0x10,0};
        mem.write_block(header, psmf, sizeof(psmf));
        ctx.r[4] = handle; ctx.r[5] = header; ctx.r[6] = out;
        invoke("sceMpegQueryStreamOffset"); EXPECT_EQ(ctx.r[2], 0u); EXPECT_EQ(mem.read_u32(out), 2048u);
        ctx.r[4] = header; ctx.r[5] = out;
        invoke("sceMpegQueryStreamSize"); EXPECT_EQ(ctx.r[2], 0u); EXPECT_EQ(mem.read_u32(out), 4096u);
        mem.write_u8(header, 'X'); ctx.r[4] = header; ctx.r[5] = out;
        invoke("sceMpegQueryStreamSize"); EXPECT_EQ(ctx.r[2], 0x806101FEu); EXPECT_EQ(mem.read_u32(out), 0u);
        ctx.r[4] = handle; invoke("sceMpegMallocAvcEsBuf"); EXPECT_EQ(ctx.r[2], 1u);
        ctx.r[4] = handle; invoke("sceMpegMallocAvcEsBuf"); EXPECT_EQ(ctx.r[2], 2u);
        ctx.r[4] = handle; ctx.r[5] = 1; invoke("sceMpegFreeAvcEsBuf"); EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = handle; invoke("sceMpegMallocAvcEsBuf"); EXPECT_EQ(ctx.r[2], 1u);
        ctx.r[4] = handle; ctx.r[5] = 0; ctx.r[6] = 0;
        invoke("sceMpegRegistStream"); const uint32_t stream = ctx.r[2]; EXPECT_TRUE(stream != 0);
        ctx.r[4] = handle; ctx.r[5] = stream; invoke("sceMpegUnRegistStream"); EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = handle; ctx.r[5] = 1; ctx.r[6] = out;
        invoke("sceMpegInitAu"); EXPECT_EQ(mem.read_u32(out + 16), 1u); EXPECT_EQ(mem.read_u32(out), 0u);
        // Data that a program copies into the decoder's own memory itself, in two pieces.
        {
            // The menu's video player has memory of its own for the picture data, not a number of a buffer.
            constexpr uint32_t au = 0x08C00000u, info = 0x08C00100u, nal = 0x08C00200u, own = 0x08C10000u;
            for (const uint32_t buffer : {1u, own, 3u}) {
                ctx.r[4] = handle; ctx.r[5] = buffer; ctx.r[6] = au; invoke("sceMpegInitAu");
                for (uint32_t i = 0; i < 32; i += 4) mem.write_u32(info + i, 0);
                mem.write_u32(info + 16, 4); mem.write_u32(info + 20, nal); mem.write_u32(info + 24, 6);
                mem.write_u32(nal, 0x02000000u); mem.write_u32(nal + 4, 0x1234u); // a length of 2, and the data
                ctx.r[4] = handle; ctx.r[5] = info; ctx.r[6] = au; invoke("sceMpegGetAvcNalAu");
                EXPECT_EQ(ctx.r[2], buffer == 3u ? 0x806101FEu : 0u);
                EXPECT_EQ(mem.read_u32(au + 20), buffer == 3u ? 0u : 6u); // with a start code
            }
            // No picture yet.
            ctx.r[4] = handle; ctx.r[5] = 0; ctx.r[6] = au; invoke("sceMpegAvcDecodeDetailIndex");
            const uint32_t without_picture = ctx.r[2];
            ctx.r[4] = handle; ctx.r[5] = au; invoke("sceMpegAvcDecodeDetail");
            EXPECT_EQ(without_picture, ctx.r[2]);

            // Copies of decoded pictures have their size in pixels. This one has a single macroblock.
            constexpr uint32_t from = 0x08C20000u, to = 0x08C21000u;
            const uint32_t sizes[8] = {128, 0, 128, 0, 64, 0, 64, 0};
            mem.write_u32(from, 16); mem.write_u32(from + 4, 16);
            for (uint32_t i = 0; i < 8; ++i) {
                mem.write_u32(from + 16 + i * 4, from + 0x100 + i * 0x100); mem.write_u32(to + 16 + i * 4, to + 0x100 + i * 0x100);
                for (uint32_t at = 0; at < 0x100; at += 4) { mem.write_u32(from + 0x100 + i * 0x100 + at, i + 1); mem.write_u32(to + 0x100 + i * 0x100 + at, 0); }
            }
            const auto* planes = nids.lookup("sceMpegbase", anypsp::nid::compute_nid("sceMpegBaseYCrCbCopy"));
            ctx.r[4] = to; ctx.r[5] = from; ctx.r[6] = 3; planes->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            for (uint32_t i = 0; i < 8; ++i) {
                const uint32_t plane = to + 0x100 + i * 0x100;
                if (sizes[i] != 0) EXPECT_EQ(mem.read_u32(plane + sizes[i] - 4), i + 1);
                EXPECT_EQ(mem.read_u32(plane + sizes[i]), 0u);
            }
            mem.write_u32(from + 4, 1025); ctx.r[4] = to; ctx.r[5] = from; ctx.r[6] = 3; planes->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x80000104u);
        }
        const auto* copy = nids.lookup("sceMpegbase", anypsp::nid::compute_nid("sceMpegBasePESpacketCopy"));
        EXPECT_TRUE(copy && copy->handler);
        if (copy && copy->handler) {
            const uint32_t copies[] = {data, 0x4A000u, out + 0x50u, 4u, data + 8, 0x4A004u, 0u, 4u};
            for (uint32_t i = 0; i < 8; ++i) mem.write_u32(out + 0x40u + i * 4, copies[i]);
            for (uint32_t i = 0; i < 12; ++i) mem.write_u8(data + i, static_cast<uint8_t>(i + 1));
            ctx.r[4] = out + 0x40u; copy->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            const auto packet = anypsp::prx::take_decoder_packet(8);
            EXPECT_EQ(packet.size(), 8u);
            if (packet.size() == 8) { EXPECT_EQ(packet[0], 1u); EXPECT_EQ(packet[3], 4u); EXPECT_EQ(packet[4], 9u); }
            EXPECT_TRUE(anypsp::prx::take_decoder_packet(8).empty()); // only once
            mem.write_u32(out + 0x44u, 0x1FFFFEu); // over the end of that memory
            ctx.r[4] = out + 0x40u; copy->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x806101FEu);
        }
        ctx.r[4] = handle; invoke("sceMpegDelete"); EXPECT_EQ(ctx.r[2], 0u); EXPECT_EQ(mem.read_u32(handle), 0u);
        ctx.r[4] = ring; invoke("sceMpegRingbufferDestruct"); EXPECT_EQ(ctx.r[2], 0u);
        ctx.dispatch_table = old_dispatch;
    }
    // A stall inside a CALL must preserve GE registers and the return stack.
    {
        const uint32_t main_list[] = {0x10080000u, 0x0A910100u, 0x0C000000u};
        const uint32_t sub_list[] = {0x01000020u, 0x04030002u, 0x0B000000u};
        mem.write_block(0x08910000u, main_list, sizeof(main_list));
        mem.write_block(0x08910100u, sub_list, sizeof(sub_list));
        anypsp::gpu::RecordingGeBackend resumed_backend;
        auto read = [&](uint32_t addr) { return mem.read_u32(addr); };
        auto state = anypsp::gpu::parse_ge_display_list(0x08910000u, 0x08910104u, read, resumed_backend);
        EXPECT_TRUE(!state.finished);
        EXPECT_EQ(state.next_pc, 0x08910104u);
        EXPECT_EQ(state.call_stack.size(), static_cast<size_t>(1));
        anypsp::gpu::resume_ge_display_list(state, 0, read, resumed_backend);
        EXPECT_TRUE(state.finished);
        EXPECT_TRUE(state.call_stack.empty());
        EXPECT_EQ(resumed_backend.prims.size(), static_cast<size_t>(1));
        if (!resumed_backend.prims.empty()) EXPECT_EQ(resumed_backend.prims[0].vaddr, 0x08000020u);
        EXPECT_EQ(resumed_backend.commands.size(), static_cast<size_t>(6));
    }

    // Queued lists remain behind a stalled list and can be cancelled.
    {
        auto ge = [&](const char* name) { return nids.lookup("sceGe_user", anypsp::nid::compute_nid(name)); };
        auto* enqueue = ge("sceGeListEnQueue");
        auto* sync = ge("sceGeListSync");
        auto* update = ge("sceGeListUpdateStallAddr");
        auto* dequeue = ge("sceGeListDeQueue");
        EXPECT_TRUE(enqueue && sync && update && dequeue);
        if (enqueue && sync && update && dequeue) {
            mem.write_u32(0x08910400u, 0x0C000000u);
            mem.write_u32(0x08910410u, 0x0C000000u);
            ctx.r[4] = 0x08910400u; ctx.r[5] = 0x08910400u;
            enqueue->handler(&ctx);
            const uint32_t first = ctx.r[2];
            ctx.r[4] = 0x08910410u; ctx.r[5] = 0;
            enqueue->handler(&ctx);
            const uint32_t second = ctx.r[2];
            ctx.r[4] = first; ctx.r[5] = 1;
            sync->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 3u);
            ctx.r[4] = second; ctx.r[5] = 1;
            sync->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            dequeue->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = first; ctx.r[5] = 0;
            update->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = first; ctx.r[5] = 1;
            sync->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = second;
            sync->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x80000100u);
            auto* get_cmd = nids.lookup("sceGe_driver", 0xDC93CFEFu);
            auto* driver_enqueue = nids.lookup("sceGe_driver", 0xAB49E76Au);
            EXPECT_TRUE(get_cmd && driver_enqueue && driver_enqueue->handler == enqueue->handler);
            if (get_cmd) {
                ctx.r[4] = 0x0C;
                get_cmd->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x0C000000u);
            }
        }
    }

    // Peeking does not consume controller samples or clear the button latch.
    {
        auto ctrl = [&](const char* name) { return nids.lookup("sceCtrl", anypsp::nid::compute_nid(name)); };
        auto* peek = ctrl("sceCtrlPeekBufferPositive");
        auto* read = ctrl("sceCtrlReadBufferPositive");
        auto* peek_latch = ctrl("sceCtrlPeekLatch");
        auto* read_latch = ctrl("sceCtrlReadLatch");
        auto* driver_peek = nids.lookup("sceCtrl_driver", 0x3A622550u);
        auto* driver_read = nids.lookup("sceCtrl_driver", 0x1F803938u);
        EXPECT_TRUE(peek && read && driver_peek && driver_read && driver_peek->handler == peek->handler &&
                    driver_read->handler == read->handler && driver_peek->handler != driver_read->handler);
        EXPECT_TRUE(peek && read && peek_latch && read_latch);
        if (peek && read && peek_latch && read_latch) {
            anypsp::prx::set_ctrl_state(0);
            anypsp::prx::set_ctrl_state(anypsp::prx::PSP_CTRL_CROSS);
            anypsp::prx::set_ctrl_state(0);
            ctx.r[4] = 0x08910200u; ctx.r[5] = 1;
            peek->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            ctx.r[5] = 64;
            read->handler(&ctx);
            EXPECT_TRUE(ctx.r[2] >= 2u);
            ctx.r[4] = 0x08910300u;
            peek_latch->handler(&ctx);
            EXPECT_TRUE((mem.read_u32(ctx.r[4]) & anypsp::prx::PSP_CTRL_CROSS) != 0);
            EXPECT_TRUE((mem.read_u32(ctx.r[4] + 4) & anypsp::prx::PSP_CTRL_CROSS) != 0);
            read_latch->handler(&ctx);
            read_latch->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = 0x08910200u; ctx.r[5] = 65;
            read->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x80000104u);
        }
        // Rapid fire: other buttons go on and off while some are held.
        auto* set_rapid = ctrl("sceCtrlSetRapidFire");
        auto* clear_rapid = ctrl("sceCtrlClearRapidFire");
        auto* driver_set = nids.lookup("sceCtrl_driver", 0x89438C13u);
        EXPECT_TRUE(read && set_rapid && clear_rapid && driver_set);
        if (read && set_rapid && clear_rapid && driver_set) {
            using namespace anypsp::prx;
            const auto set = [&](std::array<uint32_t, 7> args, const auto* handler) {
                std::copy(args.begin(), args.end(), &ctx.r[4]);
                handler->handler(&ctx);
                return ctx.r[2];
            };
            const auto next_samples = [&](int count, uint32_t button) {
                std::string seen;
                for (int i = 0; i < count; ++i) {
                    ctx.r[4] = 0x08910200u; ctx.r[5] = 1;
                    read->handler(&ctx);
                    seen += (mem.read_u32(0x08910204u) & button) != 0 ? '1' : '0';
                }
                return seen;
            };
            const uint32_t up = PSP_CTRL_UP, r = PSP_CTRL_RTRIGGER;
            EXPECT_EQ(set({16, up, up, r, 1, 1, 1}, set_rapid), 0x80000102u);
            EXPECT_EQ(set({0, up, up, r, 0, 0, 0}, set_rapid), 0x800001feu);
            EXPECT_EQ(set({0, up, up, r, 65, 1, 1}, set_rapid), 0x800001feu);
            EXPECT_EQ(set({0, up, up, 0x100000u, 1, 1, 1}, set_rapid), 0x80000023u); // volume: not for games
            EXPECT_EQ(set({15, up, up, 0x100000u, 1, 1, 1}, driver_set), 0u);
            EXPECT_EQ(set({15, 0, 0, 0, 0, 0, 0}, clear_rapid), 0u);
            EXPECT_EQ(set({16, 0, 0, 0, 0, 0, 0}, clear_rapid), 0x80000102u);

            EXPECT_EQ(set({0, up | r, up, r, 3, 2, 1}, set_rapid), 0u);
            set_ctrl_state(0);
            next_samples(1, r);
            EXPECT_EQ(next_samples(3, r), std::string("000"));
            set_ctrl_state(up);
            EXPECT_EQ(next_samples(11, r), std::string("01110110110")); // 3 on, then 1 off and 2 on
            EXPECT_EQ(next_samples(3, up), std::string("111"));
            set_ctrl_state(up | r); // in the mask, but not a trigger
            EXPECT_EQ(next_samples(4, r), std::string("1111"));
            set_ctrl_state(up); // starts from the beginning
            EXPECT_EQ(next_samples(6, r), std::string("011101"));
            // Zero means one sample on, and 64 off.
            EXPECT_EQ(set({0, up, up, r, 1, 1, 0}, set_rapid), 0u);
            EXPECT_EQ(next_samples(68, r), "01" + std::string(64, '0') + "10");
            EXPECT_EQ(set({0, 0, 0, 0, 0, 0, 0}, clear_rapid), 0u);
            EXPECT_EQ(next_samples(70, r), std::string(70, '0'));
            set_ctrl_state(0);
            next_samples(1, r);
        }
    }

    anypsp::prx::reset_vfs_handles();

    const char path_str[] = "ms0:/hello.txt";
    const char payload[] = "PSP-VFS!";
    mem.write_block(0x08904000u, path_str, sizeof(path_str));
    mem.write_block(0x08904100u, payload, sizeof(payload) - 1);

    const auto* io_open = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoOpen"));
    const auto* io_write = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoWrite"));
    const auto* io_read = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoRead"));
    const auto* io_close = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoClose"));

    ctx.r[4] = 0x08904000u;
    ctx.r[5] = 0x0202u | 0x0400u; // O_WRONLY | O_CREAT | O_TRUNC
    io_open->handler(&ctx);
    const uint32_t fd = ctx.r[2];
    EXPECT_TRUE(fd >= 3u);

    ctx.r[4] = fd;
    ctx.r[5] = 0x08904100u;
    ctx.r[6] = 8u;
    io_write->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 8u);
    io_close->handler(&ctx);

    ctx.r[4] = 0x08904000u;
    ctx.r[5] = 0x0001u; // O_RDONLY
    io_open->handler(&ctx);
    const uint32_t rfd = ctx.r[2];
    ctx.r[4] = rfd;
    ctx.r[5] = 0x08904200u;
    ctx.r[6] = 8u;
    io_read->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 8u);
    EXPECT_EQ(mem.read_cstr(0x08904200u, 8), std::string("PSP-VFS!"));
    io_close->handler(&ctx);

    // Path traversal must be rejected (both parent escape and sibling prefix bypass)
    const char bad_path[] = "ms0:/../../escape.txt";
    mem.write_block(0x08904300u, bad_path, sizeof(bad_path));
    ctx.r[4] = 0x08904300u;
    ctx.r[5] = 0x0202u;
    io_open->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x8001000Du);

    const char sib_path[] = "ms0:/../ms0_evil/pwn.txt";
    mem.write_block(0x08904340u, sib_path, sizeof(sib_path));
    ctx.r[4] = 0x08904340u;
    ctx.r[5] = 0x0202u;
    io_open->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x8001000Du);

    // Regression: sceKernelAllocPartitionMemory integer overflow guard
    ctx.r[4] = 2u;
    ctx.r[5] = 0x08904340u;
    ctx.r[6] = 0u;
    ctx.r[7] = 0xFFFFFFF8u;
    alloc_fn->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x800200D9u);

    // Regression: MIPS DIV INT32_MIN / -1 must not trap/UB
    ctx.r[8] = 0x80000000u;
    ctx.r[9] = 0xFFFFFFFFu;
    anypsp::interpret_one(&ctx, 0x0109001Au, 0x08903008u); // div $t0, $t1
    EXPECT_EQ(ctx.lo, 0x80000000u);
    EXPECT_EQ(ctx.hi, 0u);

    // Regression: unswizzle_16x8 rejects nullptr / unaligned row_bytes
    EXPECT_TRUE(anypsp::gpu::unswizzle_16x8(nullptr, 16, 8).empty());
    EXPECT_TRUE(anypsp::gpu::unswizzle_16x8(swz.data(), 10, 8).empty());

    // Real GE vertex decoding & triangle rasterization from GuestMemory
    // Vertex format: GU_COLOR_8888 (7<<2) | GU_VERTEX_32BITF (3<<7) = 0x19C
    struct TestVert {
        uint32_t color;
        float x, y, z;
    };
    const TestVert tri[3] = {
        {0xFF0000FFu, 10.0f, 10.0f, 0.0f},
        {0xFF0000FFu, 30.0f, 10.0f, 0.0f},
        {0xFF0000FFu, 10.0f, 30.0f, 0.0f},
    };
    mem.write_block(0x08905000u, tri, sizeof(tri));
    const std::vector<uint32_t> tri_dl = {
        0x1200019Cu, // VTYPE = GU_COLOR_8888 | GU_VERTEX_32BITF
        0x01905000u, // VADDR = 0x08905000 (with base 0x08000000)
        0x10080000u, // BASE  = 0x08000000
        0x0C000000u, // END (placeholder, replaced below)
    };
    const std::vector<uint32_t> tri_dl_ordered = {
        0x10080000u, // BASE  = 0x08000000
        0x1200019Cu, // VTYPE = GU_COLOR_8888 | GU_VERTEX_32BITF
        0x01905000u, // VADDR = 0x08905000
        0x04030003u, // PRIM  GU_TRIANGLES, count=3
        0x0F000000u, // FINISH
        0x0C000000u, // END
    };
    (void)tri_dl;
    mem.write_block(0x08905100u, tri_dl_ordered.data(), tri_dl_ordered.size() * sizeof(uint32_t));
    anypsp::gpu::SoftwareGeBackend rast(64, 64);
    rast.clear(0x00000000u);
    rast.set_memory_reader([&](uint32_t addr) { return mem.read_u32(addr); });
    anypsp::gpu::parse_ge_display_list(
        0x08905100u, 0, [&](uint32_t addr) { return mem.read_u32(addr); }, rast);
    EXPECT_EQ(rast.prims_received(), 1u);
    EXPECT_EQ(rast.get_pixel(14, 14), 0xFF0000FFu); // inside triangle
    EXPECT_EQ(rast.get_pixel(40, 40), 0x00000000u); // outside triangle
    EXPECT_TRUE(rast.pixels_written() > 100u);
    const fs::path ppm_path = tmp_vfs / "frame.ppm";
    fs::create_directories(tmp_vfs);
    EXPECT_TRUE(rast.save_ppm(ppm_path.string()));
    EXPECT_TRUE(fs::exists(ppm_path));

    // Z-buffer occlusion & RGBA alpha blending tests
    anypsp::gpu::SoftwareGeBackend zb(16, 16);
    zb.clear(0xFF000000u, 1.0f);
    zb.set_z_test_enabled(true);
    zb.set_pixel_depth(4, 4, 0.5f, 0xFF00FF00u); // green at z=0.5
    zb.set_pixel_depth(4, 4, 0.8f, 0xFF0000FFu); // occluded red at z=0.8
    EXPECT_EQ(zb.get_pixel(4, 4), 0xFF00FF00u);
    zb.set_pixel_depth(4, 4, 0.2f, 0xFFFF0000u); // closer blue at z=0.2
    EXPECT_EQ(zb.get_pixel(4, 4), 0xFFFF0000u);

    anypsp::gpu::SoftwareGeBackend ab(16, 16);
    ab.clear(0xFF0000FFu); // opaque red (R=255, G=0, B=0)
    ab.set_blend_enabled(true);
    ab.set_pixel(2, 2, 0x8000FF00u); // ~50% alpha green
    const uint32_t blended = ab.get_pixel(2, 2);
    EXPECT_TRUE((blended & 0xFFu) > 100u && (blended & 0xFFu) < 150u); // R blended
    EXPECT_TRUE(((blended >> 8) & 0xFFu) > 100u && ((blended >> 8) & 0xFFu) < 150u); // G blended

    // The drawing region ends the picture too. Games keep palettes to the right of it, in reach of the scissor.
    {
        anypsp::gpu::SoftwareGeBackend limited(16, 16);
        const auto draw = [&](uint32_t region) {
            limited.clear(0xFF000000u);
            limited.on_command({static_cast<uint8_t>(anypsp::gpu::GeCmd::Scissor1), 0, 0});
            limited.on_command({static_cast<uint8_t>(anypsp::gpu::GeCmd::Scissor2), (15u << 10) | 15u, 0});
            limited.on_command({static_cast<uint8_t>(anypsp::gpu::GeCmd::Region2), region, 0});
            for (int y = 0; y < 16; ++y) {
                for (int x = 0; x < 16; ++x) limited.set_pixel(x, y, 0xFFFFFFFFu);
            }
        };
        draw((5u << 10) | 7u);
        EXPECT_EQ(limited.get_pixel(7, 5), 0xFFFFFFFFu);
        EXPECT_EQ(limited.get_pixel(8, 5), 0xFF000000u);
        EXPECT_EQ(limited.get_pixel(7, 6), 0xFF000000u);
        draw((15u << 10) | 9u); // the other way around: also when only the region changes
        EXPECT_EQ(limited.get_pixel(9, 15), 0xFFFFFFFFu);
        EXPECT_EQ(limited.get_pixel(10, 15), 0xFF000000u);
    }

    // GE Scissor clipping test (SCISSOR1=0xD4, SCISSOR2=0xD5)
    anypsp::gpu::SoftwareGeBackend sc(16, 16);
    sc.clear(0x00000000u);
    sc.on_command({static_cast<uint8_t>(anypsp::gpu::GeCmd::Scissor1), (2u << 10) | 2u, 0});
    sc.on_command({static_cast<uint8_t>(anypsp::gpu::GeCmd::Scissor2), (5u << 10) | 5u, 0});
    sc.set_pixel(1, 1, 0xFFFFFFFFu); // outside scissor
    sc.set_pixel(6, 6, 0xFFFFFFFFu); // outside scissor
    sc.set_pixel(3, 3, 0xFF00FF00u); // inside scissor
    EXPECT_EQ(sc.get_pixel(1, 1), 0x00000000u);
    EXPECT_EQ(sc.get_pixel(6, 6), 0x00000000u);
    EXPECT_EQ(sc.get_pixel(3, 3), 0xFF00FF00u);

    // Perspective-correct UV interpolation check (non-uniform inv_w across triangle)
    anypsp::gpu::GeVertex pv0{0.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 1.0f};
    anypsp::gpu::GeVertex pv1{20.0f, 0.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f, 0.25f};
    anypsp::gpu::GeVertex pv2{0.0f, 20.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 1.0f, 1.0f};
    sc.clear(0);
    sc.set_scissor(0, 0, 15, 15);
    sc.draw_triangle(pv0, pv1, pv2);
    EXPECT_TRUE(sc.get_pixel(2, 2) == 0xFFFFFFFFu);

    // Real SysclibForKernel tests: __udivdi3, __umoddi3, memchr, strtoul
    const auto* sc_udiv = nids.lookup("SysclibForKernel", 0x7DEE14DEu);
    const auto* sc_umod = nids.lookup("SysclibForKernel", 0x5E8E5F42u);
    const auto* sc_mchr = nids.lookup("SysclibForKernel", 0x68A78817u);
    EXPECT_TRUE(sc_udiv && sc_umod && sc_mchr);
    // 100 / 7 = 14 rem 2
    ctx.r[4] = 100u; ctx.r[5] = 0u;
    ctx.r[6] = 7u;   ctx.r[7] = 0u;
    sc_udiv->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 14u);
    sc_umod->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 2u);
    const char hay[] = "AnyPSP";
    mem.write_block(0x08906700u, hay, sizeof(hay));
    ctx.r[4] = 0x08906700u;
    ctx.r[5] = static_cast<uint32_t>('S');
    ctx.r[6] = 6u;
    sc_mchr->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x08906704u);

    // GE texture mapping + UV sampling tests
    {
        // 2x2 RGBA8888 texture: (0,0)=red, (1,0)=green, (0,1)=blue, (1,1)=white
        const uint32_t tex_rgba[4] = {0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFFFFFFFFu};
        // The GE begins rows of a texture every 16 bytes or a multiple of it.
        const auto write_rows = [&](uint32_t addr, const void* data, size_t row) {
            for (uint32_t y = 0; y < 2u; ++y) mem.write_block(addr + y * 16u, static_cast<const uint8_t*>(data) + y * row, row);
        };
        write_rows(0x08907000u, tex_rgba, 8);

        // 2x2 GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF = 0x3 | (7<<2) | (3<<7)
        struct TexVert {
            float u, v;
            uint32_t color;
            float x, y, z;
        };
        // Full-screen quad drawn as a triangle strip. UV spans 0..3.2 so pixel (x,y)
        // samples at u = (x+0.5)/20, v = (y+0.5)/20 (two full texture repeats).
        const TexVert quad[4] = {
            {0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f},
            {3.2f, 0.0f, 0xFFFFFFFFu, 64.0f, 0.0f, 0.0f},
            {0.0f, 3.2f, 0xFFFFFFFFu, 0.0f, 64.0f, 0.0f},
            {3.2f, 3.2f, 0xFFFFFFFFu, 64.0f, 64.0f, 0.0f},
        };
        mem.write_block(0x08907100u, quad, sizeof(quad));
        TexVert quad_mod[4];
        for (int i = 0; i < 4; ++i) {
            quad_mod[i] = quad[i];
            quad_mod[i].color = 0xFF808080u; // 50% vertex color to check modulation
        }
        mem.write_block(0x08907200u, quad_mod, sizeof(quad_mod));

        // CLUT4 indices: (0,0)=0, (1,0)=1, (0,1)=2, (1,1)=3 (low nibble first)
        const uint8_t clut4_idx[2] = {0x10u, 0x32u};
        write_rows(0x089070A0u, clut4_idx, 1);
        const uint8_t clut8_idx[4] = {0u, 1u, 2u, 3u};
        write_rows(0x08907020u, clut8_idx, 2);
        uint32_t clut4_pal[16] = {};
        for (int i = 0; i < 4; ++i) clut4_pal[i] = tex_rgba[i];
        mem.write_block(0x08907300u, clut4_pal, sizeof(clut4_pal));
        std::vector<uint32_t> clut8_pal(256, 0u);
        for (int i = 0; i < 4; ++i) clut8_pal[i] = tex_rgba[i];
        mem.write_block(0x08907400u, clut8_pal.data(), clut8_pal.size() * sizeof(uint32_t));

        // GU_TEXTURE_16BIT UV quad: uv = (32767, 0) etc. scaled by 1/32768.
        struct Uv16Vert {
            uint16_t u, v;
            uint32_t color;
            float x, y, z;
        };
        const Uv16Vert uv16_quad[4] = {
            {0u, 0u, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f},
            {32767u, 0u, 0xFFFFFFFFu, 64.0f, 0.0f, 0.0f},
            {0u, 32767u, 0xFFFFFFFFu, 0.0f, 64.0f, 0.0f},
            {32767u, 32767u, 0xFFFFFFFFu, 64.0f, 64.0f, 0.0f},
        };
        mem.write_block(0x08907500u, uv16_quad, sizeof(uv16_quad));

        // GU_TEXTURE_8BIT UV quad: packed 20-byte vertices (u8,u8, color8888, pad, pos32f).
        std::vector<uint8_t> uv8_verts(4u * 20u, 0u);
        const uint8_t uv8_corners[4][2] = {{0u, 0u}, {127u, 0u}, {0u, 127u}, {127u, 127u}};
        for (int i = 0; i < 4; ++i) {
            uint8_t* p = uv8_verts.data() + static_cast<size_t>(i) * 20u;
            p[0] = uv8_corners[i][0];
            p[1] = uv8_corners[i][1];
            const uint32_t col = 0xFFFFFFFFu;
            std::memcpy(p + 4, &col, 4); // colors are 4-byte aligned
            const float pos[3] = {static_cast<float>((i == 1 || i == 3) ? 64 : 0),
                                  static_cast<float>((i >= 2) ? 64 : 0), 0.0f};
            std::memcpy(p + 8, pos, 12);
        }
        mem.write_block(0x08907600u, uv8_verts.data(), uv8_verts.size());

        anypsp::gpu::SoftwareGeBackend tex_rast(64, 64);
        tex_rast.set_memory_reader([&](uint32_t addr) { return mem.read_u32(addr); });

        auto run_tex_dl = [&](uint32_t dl_addr, uint32_t vaddr_data, uint32_t vtype,
                              uint32_t texaddr_data, uint32_t texbufwidth, uint32_t texsize,
                              uint32_t texformat, uint32_t clutaddr_data, uint32_t clutupper,
                              uint32_t clutformat, uint32_t texwrap) {
            const std::vector<uint32_t> tex_dl = {
                0x10080000u, // BASE = 0x08000000
                0x12000000u | (vtype & 0x00FFFFFFu),       // VTYPE
                0xA0000000u | (texaddr_data & 0x00FFFFF0u), // TEXADDR0
                0xA8000000u | (texbufwidth & 0x00FFFFFFu),  // TEXBUFWIDTH0
                0xB0000000u | (clutaddr_data & 0x00FFFFF0u), // CLUTADDR
                0xB1000000u | (clutupper & 0x00FFFFFFu),    // CLUTADDRUPPER
                0xB8000000u | (texsize & 0x00FFFFFFu),      // TEXSIZE0
                0xC3000000u | (texformat & 0xFu),           // TEXFORMAT
                0xC5000000u | (clutformat & 0x00FFFFFFu),   // CLUTFORMAT
                0xC7000000u | (texwrap & 0x00FFFFFFu),      // TEXWRAP
                0x1E000001u,                                // TEXTUREMAPENABLE = 1
                0x01000000u | (vaddr_data & 0x00FFFFFFu),   // VADDR
                0x04040004u,                                // PRIM TRIANGLE_STRIP, 4 verts
                0x0F000000u,                                // FINISH
                0x0C000000u,                                // END
            };
            mem.write_block(dl_addr, tex_dl.data(), tex_dl.size() * sizeof(uint32_t));
            tex_rast.clear(0xFF000000u);
            return anypsp::gpu::parse_ge_display_list(
                dl_addr, 0, [&](uint32_t addr) { return mem.read_u32(addr); }, tex_rast);
        };

        // RGBA8888 2x2 texture, repeat wrap, f32 UVs (0x19F).
        // Texture address 0x08907000: low 24 bits 0x907000 in TEXADDR0, upper nibble 8
        // in TEXBUFWIDTH0 bits 16-19, buffer width 2 pixels in bits 0-15.
        auto tex_state = run_tex_dl(0x08907900u, 0x00907100u, 0x19Fu, 0x00907000u, 0x00080002u,
                                    0x00000101u, 3u, 0u, 0u, 0u, 0u);
        EXPECT_TRUE(tex_state.finished);
        EXPECT_TRUE(tex_state.texture_map_enable);
        EXPECT_EQ(tex_state.tex_addr, 0x08907000u);
        EXPECT_EQ(tex_state.tex_buf_width, 2u);
        EXPECT_EQ(tex_state.tex_size, 0x101u);
        EXPECT_EQ(tex_state.tex_format, 3u);
        EXPECT_TRUE(tex_rast.texture_valid());
        EXPECT_EQ(tex_rast.texture_width(), 2u);
        EXPECT_EQ(tex_rast.texture_height(), 2u);
        EXPECT_EQ(tex_rast.texture_rgba().size(), static_cast<size_t>(4));
        for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);

        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);   // texel (0,0) red
        EXPECT_EQ(tex_rast.get_pixel(15, 5), 0xFF00FF00u);  // texel (1,0) green
        EXPECT_EQ(tex_rast.get_pixel(5, 15), 0xFFFF0000u);  // texel (0,1) blue
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu); // texel (1,1) white
        EXPECT_EQ(tex_rast.get_pixel(25, 5), 0xFF0000FFu);  // u=1.275 repeats to texel 0
        EXPECT_EQ(tex_rast.get_pixel(25, 25), 0xFF0000FFu); // u=v=1.275 repeats to (0,0)

        // Clamp wrap (GU_TEX_WRAP_CLAMP on S and T = 0x101): u=1.275 clamps to texel 1.
        tex_state = run_tex_dl(0x08907980u, 0x00907100u, 0x19Fu, 0x00907000u, 0x00080002u,
                               0x00000101u, 3u, 0u, 0u, 0u, 0x101u);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(25, 5), 0xFF00FF00u);   // clamp S -> texel (1,0)
        EXPECT_EQ(tex_rast.get_pixel(25, 25), 0xFFFFFFFFu);  // clamp S,T -> texel (1,1)

        // Vertex color modulation: 0xFF808080 * red texel -> 0xFF000080.
        run_tex_dl(0x08907A00u, 0x00907200u, 0x19Fu, 0x00907000u, 0x00080002u,
                   0x00000101u, 3u, 0u, 0u, 0u, 0u);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF000080u);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFF808080u);

        // TEXBUFWIDTH0 bits 16-19 supply texture address bits 24-27: a second copy of
        // the texture lives at 0x09807000, whose upper nibble 9 comes only from
        // TEXBUFWIDTH0 (TEXADDR0 carries the low 24 bits 0x807000).
        write_rows(0x09807000u, tex_rgba, 8);
        tex_state = run_tex_dl(0x08907A80u, 0x00907100u, 0x19Fu, 0x00807000u, 0x00090002u,
                               0x00000101u, 3u, 0u, 0u, 0u, 0u);
        EXPECT_EQ(tex_state.tex_addr, 0x09807000u);
        EXPECT_TRUE(tex_rast.texture_valid());
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);

        // CLUT4 (GU_PSM_T4) with a 16-entry RGBA8888 palette at CLUTADDR 0x08907300.
        // CLUTFORMAT 0x00FF03: palette format 3 (RGBA8888), mask 0xFF, shift 0, start 0.
        tex_state = run_tex_dl(0x08907B00u, 0x00907100u, 0x19Fu, 0x009070A0u, 0x00080002u,
                               0x00000101u, 4u, 0x00907300u, 0x00080000u, 0x0000FF03u, 0u);
        EXPECT_EQ(tex_state.tex_addr, 0x089070A0u);
        EXPECT_EQ(tex_state.clut_addr, 0x08907300u);
        EXPECT_EQ(tex_state.clut_format, 0x0000FF03u);
        EXPECT_EQ(tex_state.clut_shift, 0u);
        EXPECT_EQ(tex_state.clut_mask, 0xFFu);
        EXPECT_EQ(tex_state.clut_start_index, 0u);
        EXPECT_EQ(tex_state.tex_format, 4u);
        EXPECT_TRUE(tex_rast.texture_valid());
        EXPECT_EQ(tex_rast.texture_rgba().size(), static_cast<size_t>(4));
        for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(15, 5), 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(5, 15), 0xFFFF0000u);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu);

        // CLUT8 (GU_PSM_T8) with a 256-entry RGBA8888 palette at CLUTADDR 0x08907400.
        tex_state = run_tex_dl(0x08907B80u, 0x00907100u, 0x19Fu, 0x00907020u, 0x00080002u,
                               0x00000101u, 5u, 0x00907400u, 0x00080000u, 0x0000FF03u, 0u);
        EXPECT_EQ(tex_state.clut_addr, 0x08907400u);
        EXPECT_EQ(tex_state.clut_format, 0x0000FF03u);
        EXPECT_EQ(tex_state.tex_format, 5u);
        EXPECT_TRUE(tex_rast.texture_valid());
        EXPECT_EQ(tex_rast.texture_rgba().size(), static_cast<size_t>(4));
        for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(15, 5), 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(5, 15), 0xFFFF0000u);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu);

        // GU_TEXTURE_16BIT UVs (VTYPE tex bits = 2): 0x2 | 0x1C | 0x180 = 0x19E.
        run_tex_dl(0x08907C00u, 0x00907500u, 0x19Eu, 0x00907000u, 0x00080002u,
                   0x00000101u, 3u, 0u, 0u, 0u, 0u);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(50, 5), 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(5, 50), 0xFFFF0000u);
        EXPECT_EQ(tex_rast.get_pixel(50, 50), 0xFFFFFFFFu);

        // GU_TEXTURE_8BIT UVs (VTYPE tex bits = 1): 0x1 | 0x1C | 0x180 = 0x19D.
        run_tex_dl(0x08907C80u, 0x00907600u, 0x19Du, 0x00907000u, 0x00080002u,
                   0x00000101u, 3u, 0u, 0u, 0u, 0u);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(50, 5), 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(5, 50), 0xFFFF0000u);
        EXPECT_EQ(tex_rast.get_pixel(50, 50), 0xFFFFFFFFu);

        // 16-bit pixel formats: RGB565 (GU_PSM_5650), RGBA5551 and RGBA4444.
        // Same 2x2 color pattern (red, green / blue, white) encoded as 16-bit pixels.
        const uint16_t rgb565_px[4] = {0x001Fu, 0x07E0u, 0xF800u, 0xFFFFu};
        const uint16_t rgba5551_px[4] = {0x801Fu, 0x83E0u, 0xFC00u, 0xFFFFu};
        const uint16_t rgba4444_px[4] = {0xF00Fu, 0xF0F0u, 0xFF00u, 0xFFFFu};
        write_rows(0x08907040u, rgb565_px, 4);
        write_rows(0x08907060u, rgba5551_px, 4);
        write_rows(0x08907080u, rgba4444_px, 4);

        struct Fmt16Case {
            uint32_t dl_addr;
            uint32_t addr_data;
            uint32_t format;
        };
        const Fmt16Case fmt16_cases[3] = {
            {0x08907D00u, 0x00907040u, 0u}, // GU_PSM_5650 (RGB565)
            {0x08907D80u, 0x00907060u, 1u}, // GU_PSM_5551
            {0x08907E00u, 0x00907080u, 2u}, // GU_PSM_4444
        };
        for (const auto& c : fmt16_cases) {
            tex_state = run_tex_dl(c.dl_addr, 0x00907100u, 0x19Fu, c.addr_data, 0x00080002u,
                                   0x00000101u, c.format, 0u, 0u, 0u, 0u);
            EXPECT_EQ(tex_state.tex_format, c.format);
            EXPECT_TRUE(tex_rast.texture_valid());
            EXPECT_EQ(tex_rast.texture_rgba().size(), static_cast<size_t>(4));
            for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);
            EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
            EXPECT_EQ(tex_rast.get_pixel(15, 5), 0xFF00FF00u);
            EXPECT_EQ(tex_rast.get_pixel(5, 15), 0xFFFF0000u);
            EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu);
        }

        // CLUT4 with an RGB565 16-bit palette (CLUTFORMAT palette format 0, mask 0xFF).
        uint16_t pal16[16] = {};
        const uint16_t pal5650[4] = {0x001Fu, 0x07E0u, 0xF800u, 0xFFFFu};
        std::memcpy(pal16, pal5650, sizeof(pal5650));
        mem.write_block(0x08907300u, pal16, sizeof(pal16));
        tex_state = run_tex_dl(0x08907E80u, 0x00907100u, 0x19Fu, 0x009070A0u, 0x00080002u,
                               0x00000101u, 4u, 0x00907300u, 0x00080000u, 0x0000FF00u, 0u);
        EXPECT_EQ(tex_state.clut_format, 0x0000FF00u);
        EXPECT_EQ(tex_state.clut_mask, 0xFFu);
        EXPECT_TRUE(tex_rast.texture_valid());
        EXPECT_EQ(tex_rast.texture_rgba().size(), static_cast<size_t>(4));
        for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(15, 5), 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(5, 15), 0xFFFF0000u);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu);

        // CLUT4 with an RGBA5551 16-bit palette (palette format 1).
        std::memset(pal16, 0, sizeof(pal16));
        const uint16_t pal5551[4] = {0x801Fu, 0x83E0u, 0xFC00u, 0xFFFFu};
        std::memcpy(pal16, pal5551, sizeof(pal5551));
        mem.write_block(0x08907300u, pal16, sizeof(pal16));
        run_tex_dl(0x08907F00u, 0x00907100u, 0x19Fu, 0x009070A0u, 0x00080002u,
                   0x00000101u, 4u, 0x00907300u, 0x00080000u, 0x0000FF01u, 0u);
        EXPECT_TRUE(tex_rast.texture_valid());
        for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);
        EXPECT_EQ(tex_rast.get_pixel(5, 15), 0xFFFF0000u);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu);

        // CLUT8 with an RGBA4444 16-bit palette (palette format 2, 256 entries = 512 bytes).
        uint16_t pal8_4444[256] = {};
        const uint16_t pal4444[4] = {0xF00Fu, 0xF0F0u, 0xFF00u, 0xFFFFu};
        std::memcpy(pal8_4444, pal4444, sizeof(pal4444));
        mem.write_block(0x08907400u, pal8_4444, sizeof(pal8_4444));
        run_tex_dl(0x08907F80u, 0x00907100u, 0x19Fu, 0x00907020u, 0x00080002u,
                   0x00000101u, 5u, 0x00907400u, 0x00080000u, 0x0000FF02u, 0u);
        EXPECT_TRUE(tex_rast.texture_valid());
        for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);
        EXPECT_EQ(tex_rast.get_pixel(15, 5), 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu);

        // CLUT index transform (CLUTFORMAT shift/mask/start): T8, shift=1, mask=0x07,
        // start=(4<<4)=64. Indices 0,1 -> palette entry 64 (red); 2,3 -> entry 65 (green).
        // CLUTFORMAT = 3 | (1 << 2) | (0x07 << 8) | (4 << 16) = 0x040707.
        std::vector<uint32_t> transform_pal(256, 0u);
        transform_pal[64] = 0xFF0000FFu;
        transform_pal[65] = 0xFF00FF00u;
        mem.write_block(0x08907400u, transform_pal.data(), transform_pal.size() * sizeof(uint32_t));
        tex_state = run_tex_dl(0x08908000u, 0x00907100u, 0x19Fu, 0x00907020u, 0x00080002u,
                               0x00000101u, 5u, 0x00907400u, 0x00080000u, 0x00040707u, 0u);
        EXPECT_EQ(tex_state.clut_shift, 1u);
        EXPECT_EQ(tex_state.clut_mask, 7u);
        EXPECT_EQ(tex_state.clut_start_index, 64u);
        EXPECT_TRUE(tex_rast.texture_valid());
        EXPECT_EQ(tex_rast.texture_rgba()[0], 0xFF0000FFu);
        EXPECT_EQ(tex_rast.texture_rgba()[1], 0xFF0000FFu);
        EXPECT_EQ(tex_rast.texture_rgba()[2], 0xFF00FF00u);
        EXPECT_EQ(tex_rast.texture_rgba()[3], 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(5, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(15, 5), 0xFF0000FFu);
        EXPECT_EQ(tex_rast.get_pixel(5, 15), 0xFF00FF00u);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFF00FF00u);

        // T4 with a start position: CLUTFORMAT = 3 | (0x0F << 8) | (2 << 16) = 0x020F03,
        // mapping indices 0..3 to palette entries 32..35.
        std::vector<uint32_t> t4_transform_pal(256, 0u);
        for (int i = 0; i < 4; ++i) t4_transform_pal[32 + i] = tex_rgba[i];
        mem.write_block(0x08907400u, t4_transform_pal.data(), t4_transform_pal.size() * sizeof(uint32_t));
        tex_state = run_tex_dl(0x08908080u, 0x00907100u, 0x19Fu, 0x009070A0u, 0x00080002u,
                               0x00000101u, 4u, 0x00907400u, 0x00080000u, 0x00020F03u, 0u);
        EXPECT_EQ(tex_state.clut_start_index, 32u);
        EXPECT_EQ(tex_state.clut_mask, 0x0Fu);
        EXPECT_TRUE(tex_rast.texture_valid());
        for (int i = 0; i < 4; ++i) EXPECT_EQ(tex_rast.texture_rgba()[i], tex_rgba[i]);
        EXPECT_EQ(tex_rast.get_pixel(15, 15), 0xFFFFFFFFu);

        // Direct 16-bit pixel decode helpers.
        EXPECT_EQ(anypsp::gpu::decode_rgb565(0x001Fu), 0xFF0000FFu); // red
        EXPECT_EQ(anypsp::gpu::decode_rgb565(0x07E0u), 0xFF00FF00u); // green
        EXPECT_EQ(anypsp::gpu::decode_rgb565(0xF800u), 0xFFFF0000u); // blue
        EXPECT_EQ(anypsp::gpu::decode_rgb565(0xFFFFu), 0xFFFFFFFFu); // white
        EXPECT_EQ(anypsp::gpu::decode_rgb565(0x0000u), 0xFF000000u); // opaque black
        EXPECT_EQ(anypsp::gpu::decode_rgb565(0x8410u), 0xFF848284u); // r=16,g=32,b=16
        EXPECT_EQ(anypsp::gpu::decode_rgba5551(0x801Fu), 0xFF0000FFu); // red, opaque
        EXPECT_EQ(anypsp::gpu::decode_rgba5551(0x83E0u), 0xFF00FF00u); // green, opaque
        EXPECT_EQ(anypsp::gpu::decode_rgba5551(0xFC00u), 0xFFFF0000u); // blue, opaque
        EXPECT_EQ(anypsp::gpu::decode_rgba5551(0x7FFFu), 0x00FFFFFFu); // transparent white
        EXPECT_EQ(anypsp::gpu::decode_rgba5551(0x0000u), 0x00000000u); // transparent black
        EXPECT_EQ(anypsp::gpu::decode_rgba4444(0xF00Fu), 0xFF0000FFu); // red, opaque
        EXPECT_EQ(anypsp::gpu::decode_rgba4444(0xF0F0u), 0xFF00FF00u); // green, opaque
        EXPECT_EQ(anypsp::gpu::decode_rgba4444(0xFF00u), 0xFFFF0000u); // blue, opaque
        EXPECT_EQ(anypsp::gpu::decode_rgba4444(0x1234u), 0x11223344u); // a=1,r=4,g=3,b=2
        EXPECT_EQ(anypsp::gpu::decode_rgba4444(0x8000u), 0x88000000u); // alpha 8/15, black

        // Direct CLUT index transform helper (CLUTFORMAT shift / mask / start).
        EXPECT_EQ(anypsp::gpu::transform_clut_index(5u, 0x0000FF03u), 5u); // pspgl-style identity
        EXPECT_EQ(anypsp::gpu::transform_clut_index(0x0Au, 3u | (1u << 2) | (0x0Fu << 8)), 5u);
        EXPECT_EQ(anypsp::gpu::transform_clut_index(0x12u, 3u | (4u << 2) | (0x0Fu << 8)), 1u);
        // Start position 2 -> palette index 32; 32-bit palettes wrap at 256 entries.
        EXPECT_EQ(anypsp::gpu::transform_clut_index(1u, 0x0000FF03u | (2u << 16)), 33u);
        EXPECT_EQ(anypsp::gpu::transform_clut_index(1u, 0x0000FF03u | (16u << 16)), 1u);
        // 16-bit palettes can address 512 entries.
        EXPECT_EQ(anypsp::gpu::transform_clut_index(1u, 0x0000FF00u | (16u << 16)), 257u);

        // Direct sampler API follows the same wrap rules.
        uint32_t sampled = 0u;
        EXPECT_TRUE(tex_rast.sample_texture(0.25f, 0.75f, sampled));
        EXPECT_EQ(sampled, 0xFFFF0000u); // blue = texel (0,1)
        EXPECT_TRUE(tex_rast.sample_texture(0.99f, 0.01f, sampled));
        EXPECT_EQ(sampled, 0xFF00FF00u); // green = texel (1,0)
    }

    // Real RFC/FIPS crypto tests: sceAdler32, sceMd5Digest, sceSha256Digest
    const char abc[] = "abc";
    mem.write_block(0x08906000u, abc, 3);
    const auto* adler_fn = nids.lookup("sceAdler", anypsp::nid::compute_nid("sceAdler32"));
    EXPECT_TRUE(adler_fn != nullptr);
    const char wiki[] = "Wikipedia";
    mem.write_block(0x08906010u, wiki, 9);
    ctx.r[4] = 1u;
    ctx.r[5] = 0x08906010u;
    ctx.r[6] = 9u;
    adler_fn->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x11E60398u); // RFC 1950 vector

    const auto* md5_fn = nids.lookup("sceMd5", anypsp::nid::compute_nid("sceMd5Digest"));
    EXPECT_TRUE(md5_fn != nullptr);
    ctx.r[4] = 0x08906000u;
    ctx.r[5] = 3u;
    ctx.r[6] = 0x08906100u;
    md5_fn->handler(&ctx);
    // MD5("abc") = 900150983cd24fb0d6963f7d28e17f72
    EXPECT_EQ(mem.read_u8(0x08906100u), 0x90u);
    EXPECT_EQ(mem.read_u8(0x08906101u), 0x01u);
    EXPECT_EQ(mem.read_u8(0x08906102u), 0x50u);
    EXPECT_EQ(mem.read_u8(0x0890610Fu), 0x72u);

    const auto* sha256_fn = nids.lookup("sceSha256", anypsp::nid::compute_nid("sceSha256Digest"));
    EXPECT_TRUE(sha256_fn != nullptr);
    ctx.r[4] = 0x08906000u;
    ctx.r[5] = 3u;
    ctx.r[6] = 0x08906200u;
    sha256_fn->handler(&ctx);
    // SHA-256("abc") = ba7816bf8f01cfea...f20015ad
    EXPECT_EQ(mem.read_u8(0x08906200u), 0xBAu);
    EXPECT_EQ(mem.read_u8(0x08906201u), 0x78u);
    EXPECT_EQ(mem.read_u8(0x08906202u), 0x16u);
    EXPECT_EQ(mem.read_u8(0x0890621Fu), 0xADu);

    // Real sceParseUri & sceParseHttp tests
    const auto* uri_esc = nids.lookup("sceParseUri", anypsp::nid::compute_nid("sceUriEscape"));
    const auto* uri_unesc = nids.lookup("sceParseUri", anypsp::nid::compute_nid("sceUriUnescape"));
    EXPECT_TRUE(uri_esc && uri_unesc);
    const char raw_uri[] = "hello world/a?b=1";
    mem.write_block(0x08906300u, raw_uri, sizeof(raw_uri));
    ctx.r[4] = 0x08906320u; // escaped out
    ctx.r[5] = 0x0890631Cu; // escaped len out
    ctx.r[6] = 64u;
    ctx.r[7] = 0x08906300u;
    uri_esc->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    EXPECT_EQ(mem.read_cstr(0x08906320u), std::string("hello%20world%2Fa%3Fb%3D1"));
    ctx.r[4] = 0x08906380u;
    ctx.r[5] = 0x0890631Cu;
    ctx.r[6] = 64u;
    ctx.r[7] = 0x08906320u;
    uri_unesc->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 25u + 4u * 2u); // the length, and 2 more for each escaped character
    EXPECT_EQ(mem.read_cstr(0x08906380u), std::string("hello world/a?b=1"));

    const auto* uri_parse = nids.lookup("sceParseUri", anypsp::nid::compute_nid("sceUriParse"));
    const auto* uri_build = nids.lookup("sceParseUri", anypsp::nid::compute_nid("sceUriBuild"));
    EXPECT_TRUE(uri_parse && uri_build);
    const auto rebuilt = [&](const std::string& uri, uint32_t flags) {
        constexpr uint32_t kText = 0x08906F00u, kParts = 0x08907000u, kWork = 0x08907100u, kSize = 0x08907300u, kOut = 0x08907400u;
        mem.write_block(kText, uri.c_str(), static_cast<uint32_t>(uri.size() + 1));
        ctx.r[4] = kParts; ctx.r[5] = kText; ctx.r[6] = kWork; ctx.r[7] = kSize; ctx.r[8] = 0x200u;
        uri_parse->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = kOut; ctx.r[5] = kSize; ctx.r[6] = 0x100u; ctx.r[7] = kParts; ctx.r[8] = flags;
        uri_build->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        const std::string result = mem.read_cstr(kOut);
        EXPECT_EQ(mem.read_u32(kSize), static_cast<uint32_t>(result.size() + 1));
        return result;
    };
    EXPECT_EQ(rebuilt("http://me:pw@a.b:81/c?d=1#e", 0xFFu), std::string("http://me:pw@a.b:81/c?d=1#e"));
    EXPECT_EQ(rebuilt("http://me:pw@a.b:81/c?d=1#e", 0x0Bu), std::string("http://a.b/c"));
    EXPECT_EQ(rebuilt("http://me:pw@a.b:81/c?d=1#e", 0x06u), std::string("//a.b:81"));
    EXPECT_EQ(rebuilt("https://a.b:443/", 0xFFu), std::string("https://a.b/"));

    // The number of the console is the same for programs and drivers.
    for (const auto& [library, name, out] : {std::tuple{"sceOpenPSID", "sceOpenPSIDGetOpenPSID", 0x08907500u},
                                             std::tuple{"sceOpenPSID_driver", "sceOpenPSIDGetPSID", 0x08907510u}}) {
        const auto* entry = nids.lookup(library, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->handler);
        mem.write_u32(out, 0);
        ctx.r[4] = out;
        if (entry && entry->handler) entry->handler(&ctx);
        EXPECT_EQ(mem.read_u32(out), 0x50796E41u);
    }

    const auto* http_status = nids.lookup("sceParseHttp", anypsp::nid::compute_nid("sceParseHttpStatusLine"));
    EXPECT_TRUE(http_status != nullptr);
    const char status_line[] = "HTTP/1.1 200 OK\r\n";
    mem.write_block(0x08906400u, status_line, sizeof(status_line));
    ctx.r[8] = 0x08906448u; // statusCode* ($t0 in the PSP's EABI)
    ctx.r[9] = 0u;
    ctx.r[10] = 0u;
    ctx.r[4] = 0x08906400u;
    ctx.r[5] = static_cast<uint32_t>(sizeof(status_line) - 1);
    ctx.r[6] = 0x08906440u; // major*
    ctx.r[7] = 0x08906444u; // minor*
    http_status->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    EXPECT_EQ(mem.read_u32(0x08906440u), 1u);
    EXPECT_EQ(mem.read_u32(0x08906444u), 1u);
    EXPECT_EQ(mem.read_u32(0x08906448u), 200u);

    // Real sceRtc tick math (TickAddSeconds / TickAddDays)
    const auto* rtc_add_s = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcTickAddSeconds"));
    const auto* rtc_add_d = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcTickAddDays"));
    EXPECT_TRUE(rtc_add_s && rtc_add_d);
    mem.write_u32(0x08906500u, 0u);
    mem.write_u32(0x08906504u, 0u);
    ctx.r[4] = 0x08906510u;
    ctx.r[5] = 0x08906500u;
    ctx.r[6] = 5u;
    ctx.r[7] = 0u; // High word of the 64-bit seconds argument.
    rtc_add_s->handler(&ctx);
    EXPECT_EQ(mem.read_u32(0x08906510u), 5000000u);
    ctx.r[4] = 0x08906520u;
    ctx.r[5] = 0x08906510u;
    ctx.r[6] = 1u;
    rtc_add_d->handler(&ctx);
    const uint64_t expected_ticks = 86405ULL * 1000000ULL;
    const uint64_t got_ticks = static_cast<uint64_t>(mem.read_u32(0x08906520u)) |
                               (static_cast<uint64_t>(mem.read_u32(0x08906524u)) << 32);
    EXPECT_EQ(got_ticks, expected_ticks);

    // sceRtc DOS time / Win32 FILETIME / TickAddMonths roundtrips
    {
        const auto* rtc_get_dos = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcGetDosTime"));
        const auto* rtc_set_dos = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcSetDosTime"));
        const auto* rtc_get_ft = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcGetWin32FileTime"));
        const auto* rtc_set_ft = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcSetWin32FileTime"));
        const auto* rtc_add_months = nids.lookup("sceRtc", anypsp::nid::compute_nid("sceRtcTickAddMonths"));
        EXPECT_TRUE(rtc_get_dos && rtc_set_dos && rtc_get_ft && rtc_set_ft && rtc_add_months);

        auto write_datetime = [&](uint32_t addr, uint16_t year, uint16_t month, uint16_t day,
                                  uint16_t hour, uint16_t minute, uint16_t second,
                                  uint32_t microsecond) {
            mem.write_u16(addr + 0u, year);
            mem.write_u16(addr + 2u, month);
            mem.write_u16(addr + 4u, day);
            mem.write_u16(addr + 6u, hour);
            mem.write_u16(addr + 8u, minute);
            mem.write_u16(addr + 10u, second);
            mem.write_u32(addr + 12u, microsecond);
        };
        auto write_u64_mem = [&](uint32_t addr, uint64_t v) {
            mem.write_u32(addr, static_cast<uint32_t>(v & 0xFFFFFFFFu));
            mem.write_u32(addr + 4u, static_cast<uint32_t>(v >> 32));
        };
        auto read_u64_mem = [&](uint32_t addr) -> uint64_t {
            return static_cast<uint64_t>(mem.read_u32(addr)) |
                   (static_cast<uint64_t>(mem.read_u32(addr + 4u)) << 32);
        };

        // DOS time: 2024-03-15 14:37:24 -> packed date 0x586F, packed time 0x74AC -> 0x586F74AC
        write_datetime(0x08906600u, 2024, 3, 15, 14, 37, 24, 0);
        ctx.r[4] = 0x08906600u;
        ctx.r[5] = 0x08906610u;
        rtc_get_dos->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(mem.read_u32(0x08906610u), 0x586F74ACu);

        // Inverse: SetDosTime restores the original date/time fields
        ctx.r[4] = 0x08906620u;
        ctx.r[5] = 0x586F74ACu;
        rtc_set_dos->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(mem.read_u16(0x08906620u + 0u), static_cast<uint16_t>(2024));
        EXPECT_EQ(mem.read_u16(0x08906620u + 2u), static_cast<uint16_t>(3));
        EXPECT_EQ(mem.read_u16(0x08906620u + 4u), static_cast<uint16_t>(15));
        EXPECT_EQ(mem.read_u16(0x08906620u + 6u), static_cast<uint16_t>(14));
        EXPECT_EQ(mem.read_u16(0x08906620u + 8u), static_cast<uint16_t>(37));
        EXPECT_EQ(mem.read_u16(0x08906620u + 10u), static_cast<uint16_t>(24));
        EXPECT_EQ(mem.read_u32(0x08906620u + 12u), 0u);

        // DOS time has 2-second resolution: :25 truncates to :24
        write_datetime(0x08906630u, 2024, 3, 15, 14, 37, 25, 0);
        ctx.r[4] = 0x08906630u;
        ctx.r[5] = 0x08906640u;
        rtc_get_dos->handler(&ctx);
        EXPECT_EQ(mem.read_u32(0x08906640u), 0x586F74ACu);

        // Win32 FILETIME: 2024-03-15 14:37:24.500000 UTC -> 133549870445000000
        // (100 ns ticks since 1601-01-01)
        const uint64_t expected_filetime = 133549870445000000ULL;
        write_datetime(0x08906650u, 2024, 3, 15, 14, 37, 24, 500000u);
        ctx.r[4] = 0x08906650u;
        ctx.r[5] = 0x08906660u;
        rtc_get_ft->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(read_u64_mem(0x08906660u), expected_filetime);

        // Inverse: SetWin32FileTime restores the original date/time including microseconds
        // (the time itself is passed in $a2/$a3, as recorded in pspautotests rtc/convert)
        ctx.r[4] = 0x08906680u;
        ctx.r[6] = static_cast<uint32_t>(expected_filetime);
        ctx.r[7] = static_cast<uint32_t>(expected_filetime >> 32);
        rtc_set_ft->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(mem.read_u16(0x08906680u + 0u), static_cast<uint16_t>(2024));
        EXPECT_EQ(mem.read_u16(0x08906680u + 2u), static_cast<uint16_t>(3));
        EXPECT_EQ(mem.read_u16(0x08906680u + 4u), static_cast<uint16_t>(15));
        EXPECT_EQ(mem.read_u16(0x08906680u + 6u), static_cast<uint16_t>(14));
        EXPECT_EQ(mem.read_u16(0x08906680u + 8u), static_cast<uint16_t>(37));
        EXPECT_EQ(mem.read_u16(0x08906680u + 10u), static_cast<uint16_t>(24));
        EXPECT_EQ(mem.read_u32(0x08906680u + 12u), 500000u);

        // Roundtrip back through GetWin32FileTime reproduces the exact 100 ns tick
        ctx.r[4] = 0x08906680u;
        ctx.r[5] = 0x08906690u;
        rtc_get_ft->handler(&ctx);
        EXPECT_EQ(read_u64_mem(0x08906690u), expected_filetime);

        // TickAddMonths: 2024-05-15 08:30:00 +3 months = 2024-08-15 08:30:00, then -3 restores source
        const uint64_t may15_2024 = 63851328030600000ULL;
        const uint64_t aug15_2024 = 63859276830600000ULL;
        write_u64_mem(0x089066A0u, may15_2024);
        ctx.r[4] = 0x089066B0u;
        ctx.r[5] = 0x089066A0u;
        ctx.r[6] = 3u;
        rtc_add_months->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(read_u64_mem(0x089066B0u), aug15_2024);

        ctx.r[4] = 0x089066C0u;
        ctx.r[5] = 0x089066B0u;
        ctx.r[6] = static_cast<uint32_t>(-3);
        rtc_add_months->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(read_u64_mem(0x089066C0u), may15_2024);

        // Month-end clamping: 2024-01-31 00:00:00 +1 month clamps to 2024-02-29 (leap year)
        const uint64_t jan31_2024 = 63842256000000000ULL;
        const uint64_t feb29_2024 = 63844761600000000ULL;
        write_u64_mem(0x089066D0u, jan31_2024);
        ctx.r[4] = 0x089066E0u;
        ctx.r[5] = 0x089066D0u;
        ctx.r[6] = 1u;
        rtc_add_months->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(read_u64_mem(0x089066E0u), feb29_2024);
    }

    // Real PRX relocation application test (R_MIPS_32, R_MIPS_26, R_MIPS_HI16/LO16)
    anypsp::loader::LoadedElf rel_elf;
    anypsp::loader::Segment seg;
    seg.vaddr = 0x00000000u;
    seg.memsz = 0x20u;
    seg.data.assign(0x20u, 0);
    rel_elf.segments.push_back(seg);
    rel_elf.write_u32(0x00u, 0x00000010u); // R_MIPS_32
    rel_elf.write_u32(0x04u, 0x0C000004u); // jal 0x10 (R_MIPS_26)
    rel_elf.write_u32(0x08u, 0x3C040000u); // lui $a0, 0 (R_MIPS_HI16)
    rel_elf.write_u32(0x0Cu, 0x24840020u); // addiu $a0, $a0, 0x20 (R_MIPS_LO16)
    rel_elf.relocations.push_back({0x00u, 0u, anypsp::loader::R_MIPS_32, 0, ".rel.text"});
    rel_elf.relocations.push_back({0x04u, 0u, anypsp::loader::R_MIPS_26, 0, ".rel.text"});
    rel_elf.relocations.push_back({0x08u, 0u, anypsp::loader::R_MIPS_HI16, 0, ".rel.text"});
    rel_elf.relocations.push_back({0x0Cu, 0u, anypsp::loader::R_MIPS_LO16, 0, ".rel.text"});
    EXPECT_EQ(rel_elf.apply_relocations(0x08900000u), static_cast<size_t>(4));
    uint32_t v = 0;
    EXPECT_TRUE(rel_elf.read_u32(0x00u, v));
    EXPECT_EQ(v, 0x08900010u);
    EXPECT_TRUE(rel_elf.read_u32(0x04u, v));
    EXPECT_EQ(v, 0x0E240004u);
    EXPECT_TRUE(rel_elf.read_u32(0x08u, v));
    EXPECT_EQ(v, 0x3C040890u);
    EXPECT_TRUE(rel_elf.read_u32(0x0Cu, v));
    EXPECT_EQ(v, 0x24840020u);

    // The packed form of the same list, and what is wrong with damaged ones
    {
        // Two bits choose the form, one the segment, three the kind, the rest is a distance.
        const auto command = [](uint32_t form, uint32_t segment, uint32_t kind, int32_t distance) {
            return static_cast<uint16_t>(form | segment << 2 | kind << 3 | static_cast<uint32_t>(distance) << 6);
        };
        std::vector<uint8_t> list = {0, 0, 2, 3, 4, 0x00, 0x09, 0x11, 8, 7, 4, 5, 6, 2, 3, 0};
        const auto add = [&](uint16_t value) { list.insert(list.end(), {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8)}); };
        add(1u | 1u << 2 | 0x100u << 3); // the place 0x100 of the segment 1
        add(command(2, 0, 5, 0x10));     // a whole address in it
        add(command(2, 1, 1, -4));       // a call
        add(command(3, 0, 2, 8));        // an upper half,
        add(0xFFF0);                     // its lower one
        add(command(2, 0, 3, 4));        // and the instruction with that
        const auto read = anypsp::loader::read_packed_relocations(list, 2);
        EXPECT_EQ(read.size(), size_t{4});
        const struct {
            uint32_t offset, target;
            uint8_t type;
            int16_t low;
        } expected[] = {{0x110, 0, anypsp::loader::R_MIPS_32, 0}, {0x10C, 1, anypsp::loader::R_MIPS_26, 0},
                        {0x114, 0, anypsp::loader::R_MIPS_HI16, -16}, {0x118, 0, anypsp::loader::R_MIPS_LO16, -16}};
        for (size_t i = 0; i < read.size() && i < 4; ++i) {
            EXPECT_TRUE(read[i].segment == 1 && read[i].offset == expected[i].offset && read[i].target == expected[i].target);
            EXPECT_TRUE(read[i].type == expected[i].type && read[i].low == expected[i].low);
        }
        for (size_t size = 0; size < list.size(); ++size) {
            try {
                EXPECT_TRUE(anypsp::loader::read_packed_relocations(std::span(list).first(size), 2).size() < 4);
            } catch (const std::runtime_error&) {
            }
        }
        // An upper half that names its lower one does not wait for the next instruction.
        anypsp::loader::LoadedElf named;
        named.segments.push_back(seg);
        named.write_u32(0x08u, 0x3C040001u);
        named.relocations.push_back({0x08u, 0u, anypsp::loader::R_MIPS_HI16, 0, "", int16_t{-16}});
        EXPECT_EQ(named.apply_relocations(0x08900000u), size_t{1});
        EXPECT_TRUE(named.read_u32(0x08u, v) && v == 0x3C040891u);
        named.write_u32(0x08u, 0x3C040001u);
        named.apply_relocations(0x08908000u);
        EXPECT_TRUE(named.read_u32(0x08u, v) && v == 0x3C040891u);
        named.write_u32(0x08u, 0x3C040001u);
        named.apply_relocations(0x08908010u);
        EXPECT_TRUE(named.read_u32(0x08u, v) && v == 0x3C040892u);
    }

    // GP follows its own relocation, which may count from the second segment.
    for (const uint32_t second : {0u, 0x5000u}) {
        anypsp::loader::LoadedElf with_gp;
        anypsp::loader::Segment first;
        first.memsz = 0x100u;
        first.data.assign(0x100u, 0);
        with_gp.segments.push_back(first);
        with_gp.module_info.valid = true;
        with_gp.module_info.address = 0x40u;
        with_gp.module_info.gp_value = 0x7FF0u;
        with_gp.write_u32(0x60u, 0x7FF0u);
        with_gp.relocations.push_back({0x60u, second, anypsp::loader::R_MIPS_32, 0, ".rel.data"});
        with_gp.rebase(0x08804000u);
        EXPECT_EQ(with_gp.module_info.gp_value, 0x0880BFF0u + second);
    }

    // New PRX modules: scePower, sceGe Edram, sceKernel mutex
    const auto* pwr_cpu = nids.lookup("scePower", anypsp::nid::compute_nid("scePowerGetCpuClockFrequency"));
    EXPECT_TRUE(pwr_cpu != nullptr);
    pwr_cpu->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 222u);

    const auto* edram_addr = nids.lookup("sceGe_user", anypsp::nid::compute_nid("sceGeEdramGetAddr"));
    const auto* edram_size = nids.lookup("sceGe_user", anypsp::nid::compute_nid("sceGeEdramGetSize"));
    EXPECT_TRUE(edram_addr != nullptr && edram_size != nullptr);
    edram_addr->handler(&ctx);
    EXPECT_EQ(ctx.r[2], anypsp::VRAM_BASE);
    edram_size->handler(&ctx);
    EXPECT_EQ(ctx.r[2], anypsp::VRAM_SIZE);

    edram_size->handler(&ctx);
    EXPECT_EQ(ctx.r[2], anypsp::VRAM_SIZE);

    // Live sceGeListEnQueue -> default SoftwareGeBackend rendering test
    anypsp::prx::default_ge_backend().clear(0x00000000u);
    const auto* ge_enq = nids.lookup("sceGe_user", anypsp::nid::compute_nid("sceGeListEnQueue"));
    EXPECT_TRUE(ge_enq != nullptr);
    ctx.r[4] = 0x08905100u; // same triangle DL as above
    ctx.r[5] = 0;
    ctx.r[7] = 0; // no options
    ge_enq->handler(&ctx);
    EXPECT_TRUE(ctx.r[2] >= 1u);
    EXPECT_EQ(anypsp::prx::default_ge_backend().get_pixel(14, 14), 0xFF0000FFu);

    // sceDisplay state tracking
    const auto* disp_set = nids.lookup("sceDisplay", anypsp::nid::compute_nid("sceDisplaySetFrameBuf"));
    EXPECT_TRUE(disp_set != nullptr);
    ctx.r[4] = 0x04044000u;
    ctx.r[5] = 512u;
    ctx.r[6] = 3u;
    ctx.r[7] = 1u;
    disp_set->handler(&ctx);
    EXPECT_EQ(anypsp::prx::get_display_state().fb_addr, 0x04044000u);
    EXPECT_EQ(anypsp::prx::get_display_state().buffer_width, 512);

    // sceCtrl live button state
    const auto* ctrl_mode = nids.lookup("sceCtrl", anypsp::nid::compute_nid("sceCtrlSetSamplingMode"));
    ctx.r[4] = 1u;
    ctrl_mode->handler(&ctx);
    anypsp::prx::set_ctrl_state(anypsp::prx::PSP_CTRL_CROSS | anypsp::prx::PSP_CTRL_START, 200, 50);
    const auto* ctrl_read = nids.lookup("sceCtrl", anypsp::nid::compute_nid("sceCtrlReadBufferPositive"));
    ctx.r[4] = 0x08906000u;
    ctx.r[5] = 1u;
    ctrl_read->handler(&ctx);
    EXPECT_EQ(mem.read_u32(0x08906004u), anypsp::prx::PSP_CTRL_CROSS | anypsp::prx::PSP_CTRL_START);
    EXPECT_EQ(mem.read_u8(0x08906008u), 200u);
    EXPECT_EQ(mem.read_u8(0x08906009u), 50u);

    // GE line rasterization + matrix registers
    rast.clear(0);
    rast.draw_line(2, 2, 10, 2, 0x00FF00FFu);
    EXPECT_EQ(rast.get_pixel(6, 2), 0x00FF00FFu);
    rast.on_command({static_cast<uint8_t>(anypsp::gpu::GeCmd::WorldMatrixNum), 0, 0});
    rast.on_command({static_cast<uint8_t>(anypsp::gpu::GeCmd::WorldMatrixData), 0x3F8000u, 0}); // 1.0f
    EXPECT_EQ(rast.world_matrix()[0], 1.0f);

    // sceIo directory ops (mkdir / dopen / dread / dclose / rename / rmdir)
    const char dir_path[] = "ms0:/mydir";
    mem.write_block(0x08907000u, dir_path, sizeof(dir_path));
    const auto* io_mkdir = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoMkdir"));
    const auto* io_dopen = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoDopen"));
    const auto* io_dread = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoDread"));
    const auto* io_dclose = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoDclose"));
    const auto* io_rmdir = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid("sceIoRmdir"));
    ctx.r[4] = 0x08907000u;
    io_mkdir->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0u);

    const char root_ms0[] = "ms0:/";
    mem.write_block(0x08907100u, root_ms0, sizeof(root_ms0));
    ctx.r[4] = 0x08907100u;
    io_dopen->handler(&ctx);
    const uint32_t dfd = ctx.r[2];
    EXPECT_TRUE(dfd >= 1u);
    ctx.r[4] = dfd;
    ctx.r[5] = 0x08907200u;
    io_dread->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 1u);
    io_dclose->handler(&ctx);

    ctx.r[4] = 0x08907000u;
    io_rmdir->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0u);

    // sceUmd & sceUtility
    const auto* umd_act = nids.lookup("sceUmdUser", anypsp::nid::compute_nid("sceUmdActivate"));
    const auto* umd_stat = nids.lookup("sceUmdUser", anypsp::nid::compute_nid("sceUmdGetDriveStat"));
    const char disc_name[] = "disc0:";
    mem.write_block(0x08907000u, disc_name, sizeof disc_name);
    ctx.r[4] = 1u;
    ctx.r[5] = 0x08907000u;
    umd_act->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    umd_stat->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x32u);

    const auto* util_int = nids.lookup("sceUtility", anypsp::nid::compute_nid("sceUtilityGetSystemParamInt"));
    ctx.r[4] = 8u; // Language = English (1)
    ctx.r[5] = 0x08907400u;
    util_int->handler(&ctx);
    EXPECT_EQ(mem.read_u32(0x08907400u), 1u);

    // VFPU unary math ops (vabs, vneg, vrcp, vrsq, vsqrt, vsin, vcos)
    ctx.vf[0] = 4.0f; // S000
    anypsp::interpret_one(&ctx, 0xD0160000u, 0x08903010u); // vsqrt.s S000, S000 -> 2.0
    EXPECT_EQ(ctx.vf[0], 2.0f);
    anypsp::interpret_one(&ctx, 0xD0100000u, 0x08903014u); // vrcp.s  S000, S000 -> 0.5
    EXPECT_EQ(ctx.vf[0], 0.5f);
    anypsp::interpret_one(&ctx, 0xD0020000u, 0x08903018u); // vneg.s  S000, S000 -> -0.5
    EXPECT_EQ(ctx.vf[0], -0.5f);
    anypsp::interpret_one(&ctx, 0xD0010000u, 0x0890301Cu); // vabs.s  S000, S000 -> 0.5
    EXPECT_EQ(ctx.vf[0], 0.5f);
    ctx.vf[0] = 1.0f;
    anypsp::interpret_one(&ctx, 0xD0120000u, 0x08903020u); // vsin.s  S000, S000 -> sin(pi/2)=1
    EXPECT_TRUE(ctx.vf[0] > 0.999f && ctx.vf[0] <= 1.001f);
    ctx.vf[0] = 0.0f;
    anypsp::interpret_one(&ctx, 0xD0130000u, 0x08903024u); // vcos.s  S000, S000 -> cos(0)=1
    EXPECT_TRUE(ctx.vf[0] > 0.999f && ctx.vf[0] <= 1.001f);

    // sceReg open registry/category & read key
    const auto* reg_open = nids.lookup("sceReg", anypsp::nid::compute_nid("sceRegOpenRegistry"));
    const auto* reg_cat = nids.lookup("sceReg", anypsp::nid::compute_nid("sceRegOpenCategory"));
    const auto* reg_get = nids.lookup("sceReg", anypsp::nid::compute_nid("sceRegGetKeyValue"));
    EXPECT_TRUE(reg_open && reg_cat && reg_get);
    ctx.r[4] = 0;
    ctx.r[5] = 1;
    ctx.r[6] = 0x08907500u;
    reg_open->handler(&ctx);
    EXPECT_EQ(mem.read_u32(0x08907500u), 0u); // the only one
    const auto open_category = [&](uint32_t registry, std::string_view path) {
        mem.write_block(0x08907510u, path.data(), path.size());
        mem.write_u8(0x08907510u + static_cast<uint32_t>(path.size()), 0);
        ctx.r[4] = registry;
        ctx.r[5] = 0x08907510u;
        ctx.r[6] = 1;
        ctx.r[7] = 0x08907504u;
        reg_cat->handler(&ctx);
        return ctx.r[2];
    };
    // Recorded on a PSP.
    EXPECT_EQ(open_category(0, ""), 0x80082716u);
    EXPECT_EQ(open_category(0, "/"), 0x80082716u);
    EXPECT_EQ(open_category(1337, "/DATA/FONT"), 0x80082715u);
    EXPECT_EQ(open_category(0, "/DATA/FANT"), 0x80082718u);
    EXPECT_EQ(mem.read_u32(0x08907504u), 0xFFFFFFFFu);
    EXPECT_EQ(open_category(0, "/DATA/FONT/PROPERTY/INFO17"), 0u);
    const auto reg_by_name = [&](const char* function, std::string_view key, uint32_t data, uint32_t size) {
        const auto* entry = nids.lookup("sceReg", anypsp::nid::compute_nid(function));
        mem.write_block(0x08907510u, key.data(), key.size());
        mem.write_u8(0x08907510u + static_cast<uint32_t>(key.size()), 0);
        ctx.r[4] = mem.read_u32(0x08907504u);
        ctx.r[5] = 0x08907510u;
        ctx.r[6] = data;
        ctx.r[7] = size;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    EXPECT_EQ(reg_by_name("sceRegGetKeyValueByName", "file_name", 0x08907540u, 32), 0u);
    EXPECT_EQ(mem.read_cstr(0x08907540u), std::string("kr0.pgf"));
    EXPECT_EQ(reg_by_name("sceRegGetKeyValueByName", "h_size", 0x08907540u, 4), 0u);
    EXPECT_EQ(mem.read_u32(0x08907540u), 648u);
    // A program adds a folder with a number, which it writes with more bytes than needed.
    EXPECT_EQ(open_category(0, "/DATA/FONT/PROPERTY"), 0u);
    EXPECT_EQ(reg_by_name("sceRegCreateKey", "INFO18", 1, 0), 0u);
    EXPECT_EQ(reg_by_name("sceRegCreateKey", "INFO18", 1, 0), 0x80082728u);
    EXPECT_EQ(open_category(0, "/DATA/FONT/PROPERTY/INFO18"), 0u);
    EXPECT_EQ(reg_by_name("sceRegCreateKey", "h_size", 2, 4), 0u);
    mem.write_u32(0x08907540u, 77);
    EXPECT_EQ(reg_by_name("sceRegSetKeyValue", "h_size", 0x08907540u, 32), 0u);
    EXPECT_EQ(reg_by_name("sceRegGetKeyInfoByName", "h_size", 0x08907544u, 0x08907548u), 0u);
    EXPECT_EQ(mem.read_u32(0x08907544u), 2u);
    EXPECT_EQ(mem.read_u32(0x08907548u), 4u);
    EXPECT_EQ(reg_by_name("sceRegGetKeyValueByName", "h_size", 0x08907544u, 4), 0u);
    EXPECT_EQ(mem.read_u32(0x08907544u), 77u);
    EXPECT_EQ(open_category(0, "/CONFIG/VIDEO"), 0u);
    EXPECT_EQ(reg_by_name("sceRegGetKeyValueByName", "sound_language", 0x08907540u, 2), 0u);
    EXPECT_EQ(mem.read_u16(0x08907540u), 0x3030u);
    EXPECT_EQ(open_category(0, "/CONFIG/SYSTEM/XMB"), 0u);
    // The kernel copies from the start to the end, also onto its own source.
    mem.write_block(0x08907540u, "abcdefgh", 8);
    ctx.r[4] = 0x08907542u;
    ctx.r[5] = 0x08907540u;
    ctx.r[6] = 6;
    nids.lookup("Kernel_Library", 0x1839852Au)->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0x08907542u);
    EXPECT_EQ(mem.read_u32(0x08907544u), 0x62616261u); // "abab"
    EXPECT_TRUE(mem.read_u32(0x08907504u) >= 100u);
    ctx.r[4] = mem.read_u32(0x08907504u);
    const auto* reg_info = nids.lookup("sceReg", anypsp::nid::compute_nid("sceRegGetKeyInfo"));
    EXPECT_TRUE(reg_info && reg_info->handler);
    mem.write_block(0x08907510u, "language", 9);
    ctx.r[5] = 0x08907510u;
    ctx.r[6] = 0x0890750Cu;
    ctx.r[7] = ctx.r[8] = 0;
    if (reg_info && reg_info->handler)
        reg_info->handler(&ctx);
    EXPECT_EQ(ctx.r[2], 0u);
    ctx.r[5] = mem.read_u32(0x0890750Cu);
    ctx.r[6] = 0x08907508u;
    ctx.r[7] = 4u;
    reg_get->handler(&ctx);
    EXPECT_EQ(mem.read_u32(0x08907508u), 1u);

    // sceSasCore init + voice + core mix
    const auto* sas_init = nids.lookup("sceSasCore", anypsp::nid::compute_nid("__sceSasInit"));
    const auto* sas_core = nids.lookup("sceSasCore", anypsp::nid::compute_nid("__sceSasCore"));
    EXPECT_TRUE(sas_init && sas_core);
    constexpr uint32_t sas_state = 0x08907000u;
    const auto init_sas = [&] {
        ctx.r[4] = sas_state;
        ctx.r[5] = 64u;    // grain
        ctx.r[6] = 32u;    // voices
        ctx.r[7] = 0u;     // stereo
        ctx.r[8] = 44100u; // sample rate
        sas_init->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = sas_state;
    };
    init_sas();
    mem.write_u32(0x08907600u, 0xDEADBEEFu);
    ctx.r[5] = 0x08907600u;
    sas_core->handler(&ctx);
    EXPECT_EQ(mem.read_u32(0x08907600u), 0u);

    // VFPU vmidt.q / vmmov.q / vscl.p
    ctx.vf.fill(9.0f);
    anypsp::interpret_one(&ctx, 0xF3838080u, 0x08903028u); // vmidt.q M000
    EXPECT_EQ(ctx.vf[0], 1.0f);
    EXPECT_EQ(ctx.vf[1], 0.0f);
    EXPECT_EQ(ctx.vf[5], 1.0f);
    EXPECT_EQ(ctx.vf[15], 1.0f);
    anypsp::interpret_one(&ctx, 0xF3808084u, 0x0890302Cu); // vmmov.q M100, M000
    EXPECT_EQ(ctx.vf[16], 1.0f);
    EXPECT_EQ(ctx.vf[17], 0.0f);

    // VFPU vmmul.q (M200 = M000 * M100, identity * M100 == M100)
    ctx.vf.fill(0.0f);
    ctx.vf[0] = 1.0f; ctx.vf[5] = 1.0f; ctx.vf[10] = 1.0f; ctx.vf[15] = 1.0f; // M000 = I
    ctx.vf[16 + 0] = 3.0f; ctx.vf[16 + 4] = 5.0f; ctx.vf[16 + 1] = 7.0f;     // M100
    // vmmul.q M200 (vd=0x08), M000 (vs=0x00), M100 (vt=0x04)
    anypsp::interpret_one(&ctx, 0xF0048088u, 0x08903030u);
    EXPECT_EQ(ctx.vf[32 + 0], 3.0f);
    EXPECT_EQ(ctx.vf[32 + 4], 5.0f);
    EXPECT_EQ(ctx.vf[32 + 1], 7.0f);

    // sceSasCore real PCM voice mixing
    const auto sas_call = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
        const auto* e = nids.lookup("sceSasCore", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(e && e->handler);
        ctx.r[4] = sas_state; ctx.r[5] = a; ctx.r[6] = b; ctx.r[7] = c; ctx.r[8] = d; ctx.r[9] = 0u;
        e->handler(&ctx);
        return ctx.r[2];
    };
    const int16_t voice_pcm[4] = {1000, -500, 2000, 3000};
    mem.write_block(0x08907900u, voice_pcm, sizeof(voice_pcm));
    init_sas();
    EXPECT_EQ(sas_call("__sceSasGetEndFlag"), 0xFFFFFFFFu);
    EXPECT_EQ(sas_call("__sceSasSetVoicePCM", 0, 0x08907900u, 4, 0xFFFFFFFFu), 0u);
    EXPECT_EQ(sas_call("__sceSasSetVolume", 0, 0x1000u, 0x800u, 0), 0u);
    EXPECT_EQ(sas_call("__sceSasSetADSR", 0, 1u, 0x7FFFFFFFu), 0u); // instant attack
    EXPECT_EQ(sas_call("__sceSasSetVolume", 0, 0x1001u, 0, 0), 0x80420018u);
    EXPECT_EQ(sas_call("__sceSasSetPitch", 0, 0x4001u), 0x80420012u);
    EXPECT_EQ(sas_call("__sceSasSetKeyOff", 0), 0x80420016u); // not playing yet
    EXPECT_EQ(sas_call("__sceSasSetKeyOn", 0), 0u);
    EXPECT_EQ(sas_call("__sceSasSetKeyOn", 32), 0x80420010u);
    EXPECT_EQ(sas_call("__sceSasCore", 0x0890D000u), 0u);
    // A voice starts 32 samples late, and its attack takes one more.
    EXPECT_EQ(static_cast<int16_t>(mem.read_u16(0x0890D000u + 31u * 4u)), 0);
    EXPECT_EQ(static_cast<int16_t>(mem.read_u16(0x0890D000u + 33u * 4u)), -500);
    EXPECT_EQ(static_cast<int16_t>(mem.read_u16(0x0890D000u + 33u * 4u + 2u)), -250);
    EXPECT_EQ(sas_call("__sceSasGetEndFlag"), 0xFFFFFFFFu); // four samples have run out

    // Real MsgPipe FIFO send/receive roundtrip
    const auto* mp_create = nids.lookup("ThreadManForUser", anypsp::nid::compute_nid("sceKernelCreateMsgPipe"));
    const auto* mp_send = nids.lookup("ThreadManForUser", anypsp::nid::compute_nid("sceKernelSendMsgPipe"));
    const auto* mp_recv = nids.lookup("ThreadManForUser", anypsp::nid::compute_nid("sceKernelReceiveMsgPipe"));
    const auto* mp_del = nids.lookup("ThreadManForUser", anypsp::nid::compute_nid("sceKernelDeleteMsgPipe"));
    EXPECT_TRUE(mp_create && mp_send && mp_recv && mp_del);
    ctx.r[4] = 0x08907900u; // name
    ctx.r[5] = 2u;          // user partition
    ctx.r[6] = 0u;
    ctx.r[7] = 0x100u;      // buffer size
    ctx.r[8] = 0u;
    mp_create->handler(&ctx);
    const uint32_t mpp_id = ctx.r[2];
    const char msgpipe_data[] = "PIPE";
    mem.write_block(0x08907A00u, msgpipe_data, 4);
    ctx.r[4] = mpp_id;
    ctx.r[5] = 0x08907A00u;
    ctx.r[6] = 4u;
    ctx.r[7] = ctx.r[8] = ctx.r[9] = 0u;
    mp_send->handler(&ctx);
    ctx.r[5] = 0x08907A10u;
    ctx.r[6] = 4u;
    mp_recv->handler(&ctx);
    EXPECT_EQ(mem.read_cstr(0x08907A10u, 4), std::string("PIPE"));
    mp_del->handler(&ctx);

    // sceAudio: channel reservation, ring-buffered stereo PCM output, panning/volume,
    // blocking pacing via the virtual fallback clock, and safe opt-in waveOut path.
    {
        using namespace anypsp::prx;
        reset_audio_output();
        set_audio_output_enabled(false);
        set_audio_pcm_observer(nullptr);

        const auto* a_reserve = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioChReserve"));
        const auto* a_release = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioChRelease"));
        const auto* a_out = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioOutput"));
        const auto* a_out_block = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioOutputBlocking"));
        const auto* a_pan = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioOutputPanned"));
        const auto* a_vol = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioChangeChannelVolume"));
        const auto* a_rest = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioGetChannelRestLen"));
        const auto* a_rest2 = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioGetChannelRestLength"));
        const auto* a_setlen = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioSetChannelDataLen"));
        const auto* a_freq = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioSetFrequency"));
        EXPECT_TRUE(a_reserve && a_release && a_out && a_out_block && a_pan && a_vol &&
                    a_rest && a_rest2 && a_setlen && a_freq);

        // Default host state: live output disabled, so playback uses the virtual clock.
        AudioOutputState ast = get_audio_state();
        EXPECT_TRUE(!ast.output_enabled && !ast.device_active);
        EXPECT_EQ(ast.sample_rate, 44100u);

        // Argument validation on reserve.
        ctx.r[4] = 0u; ctx.r[5] = 100u; ctx.r[6] = 0u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260006u); // unaligned sample count
        ctx.r[5] = 64u; ctx.r[6] = 0x20u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260007u); // invalid format
        ctx.r[4] = 9u; ctx.r[5] = 64u; ctx.r[6] = 0u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260003u); // invalid channel

        // Reserve channel 2 (256 stereo frames) and the next free channel (7 -> mono).
        ctx.r[4] = 2u; ctx.r[5] = 256u; ctx.r[6] = 0u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 2u);
        ctx.r[4] = 2u; ctx.r[5] = 256u; ctx.r[6] = 0u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260003u); // already reserved
        ctx.r[4] = static_cast<uint32_t>(-1); ctx.r[5] = 128u; ctx.r[6] = 0x10u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 7u);
        ast = get_audio_state();
        EXPECT_TRUE(ast.channels[2].reserved && ast.channels[7].reserved);
        EXPECT_EQ(ast.channels[2].sample_count, 256u);
        EXPECT_EQ(ast.channels[2].format, 0u);
        EXPECT_EQ(ast.channels[7].format, 0x10u);
        ctx.r[4] = 7u;
        a_release->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = 7u;
        a_release->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260008u); // not reserved

        // Output on a non-reserved channel fails with CHANNEL_NOT_INIT.
        ctx.r[4] = 7u; ctx.r[5] = 0x8000u; ctx.r[6] = 0x08908000u;
        a_out->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260001u);

        // Synthetic stereo PCM: constant (8000, -4000) per frame.
        std::vector<int16_t> pcm2(256 * 2);
        for (uint32_t i = 0; i < 256; ++i) {
            pcm2[i * 2] = 8000;
            pcm2[i * 2 + 1] = -4000;
        }
        mem.write_block(0x08908000u, pcm2.data(), pcm2.size() * sizeof(int16_t));

        std::vector<int16_t> observed;
        uint64_t observed_frames = 0;
        set_audio_pcm_observer([&](const int16_t* s, size_t frames) {
            observed.assign(s, s + frames * 2);
            observed_frames = frames;
        });

        // Non-blocking panned output scales left by 0.5 and right by 0.25.
        anypsp::host_clock_only_waits();
        ctx.r[4] = 2u; ctx.r[5] = 0x4000u; ctx.r[6] = 0x2000u; ctx.r[7] = 0x08908000u;
        a_pan->handler(&ctx);
        std::this_thread::sleep_for(std::chrono::milliseconds(20)); // longer than the sound, like a busy computer
        EXPECT_EQ(ctx.r[2], 256u);
        EXPECT_EQ(observed_frames, 256u);
        EXPECT_EQ(observed.size(), 512u);
        EXPECT_EQ(observed[0], 4000);
        EXPECT_EQ(observed[1], -1000);
        EXPECT_EQ(observed[510], 4000);
        EXPECT_EQ(observed[511], -1000);
        ast = get_audio_state();
        EXPECT_TRUE(ast.queued_frames > 0u && ast.queued_frames <= 256u);
        EXPECT_TRUE(ast.channels[2].rest_frames > 0u && ast.channels[2].rest_frames <= 256u);
        EXPECT_EQ(ast.frames_queued_total, 256u);

        // A second non-blocking call while the channel is still playing is busy.
        ctx.r[4] = 2u; ctx.r[5] = 0x8000u; ctx.r[6] = 0x08908000u;
        a_out->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260002u);

        // Rest-length queries report pending frames without modifying state.
        ctx.r[4] = 2u;
        a_rest->handler(&ctx);
        const uint32_t rest1 = ctx.r[2];
        EXPECT_TRUE(rest1 > 0u && rest1 <= 256u);
        a_rest2->handler(&ctx);
        EXPECT_TRUE(ctx.r[2] > 0u && ctx.r[2] <= rest1);

        // ChangeChannelConfig rejects invalid format and allows valid changes while idle.
        const auto* a_cfg = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioChangeChannelConfig"));
        EXPECT_TRUE(a_cfg != nullptr);
        ctx.r[4] = 2u; ctx.r[5] = 0x20u;
        a_cfg->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260007u);

        // SetChannelDataLen validation (aligned/nonzero) and length change.
        ctx.r[4] = 3u; ctx.r[5] = 1024u;
        a_setlen->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260001u); // channel 3 not reserved
        ctx.r[4] = 2u; ctx.r[5] = 100u;
        a_setlen->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80260006u);

        // Blocking output: first buffer queues immediately; the next call blocks until the
        // previous buffer has played out on the virtual 44.1 kHz clock (~23 ms for 1024 frames).
        ctx.r[4] = 3u; ctx.r[5] = 1024u; ctx.r[6] = 0u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 3u);
        std::vector<int16_t> pcm3(1024 * 2);
        for (uint32_t i = 0; i < 1024; ++i) {
            pcm3[i * 2] = 8000;
            pcm3[i * 2 + 1] = -4000;
        }
        mem.write_block(0x08908400u, pcm3.data(), pcm3.size() * sizeof(int16_t));
        ctx.r[4] = 3u; ctx.r[5] = 0x8000u; ctx.r[6] = 0x08908400u;
        a_out->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 1024u);

        // Stored channel volumes: left 0.5, right 0.25; negative output volume leaves them alone.
        // Set left 0.5 / right 0.25; -1 leaves that side unchanged.
        ctx.r[4] = 3u; ctx.r[5] = 0x4000u; ctx.r[6] = static_cast<uint32_t>(-1);
        a_vol->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[5] = static_cast<uint32_t>(-1); ctx.r[6] = 0x2000u;
        a_vol->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[5] = 0x10000u; ctx.r[6] = 0u;
        a_vol->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x8026000Bu); // volume out of range

        const uint64_t t0 = anypsp::host_now_us();
        ctx.r[4] = 3u; ctx.r[5] = static_cast<uint32_t>(-1); ctx.r[6] = 0x08908400u;
        a_out_block->handler(&ctx);
        const uint64_t elapsed = anypsp::host_now_us() - t0;
        EXPECT_EQ(ctx.r[2], 1024u);
        EXPECT_TRUE(elapsed >= 20'000u && elapsed < 30'000u);
        EXPECT_EQ(observed_frames, 1024u);
        EXPECT_EQ(observed[0], 4000);
        EXPECT_EQ(observed[1], -1000);
        ast = get_audio_state();
        EXPECT_TRUE(ast.channels[3].rest_frames > 0u);

        // After waiting for the queued buffer, the virtual clock has consumed it.
        anypsp::host_sleep_until_us(anypsp::host_now_us() + 60'000u);
        ast = get_audio_state();
        EXPECT_EQ(ast.channels[3].rest_frames, 0u);
        EXPECT_TRUE(ast.frames_played_total >= 2048u);
        anypsp::host_clock_resume();

        // SetFrequency validates 44.1/48 kHz and updates the output rate.
        ctx.r[4] = 12345u;
        a_freq->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x8026000Au);
        ctx.r[4] = 48000u;
        a_freq->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(get_audio_state().sample_rate, 48000u);
        ctx.r[4] = 44100u;
        a_freq->handler(&ctx);
        EXPECT_EQ(get_audio_state().sample_rate, 44100u);

        // Mono channel: one input sample is duplicated to both stereo outputs.
        ctx.r[4] = 1u; ctx.r[5] = 64u; ctx.r[6] = 0x10u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 1u);
        std::vector<int16_t> mono(64, 12000);
        mem.write_block(0x0890A000u, mono.data(), mono.size() * sizeof(int16_t));
        ctx.r[4] = 1u; ctx.r[5] = 0x8000u; ctx.r[6] = 0x0890A000u;
        a_out->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 64u);
        EXPECT_EQ(observed_frames, 64u);
        EXPECT_EQ(observed[0], 12000);
        EXPECT_EQ(observed[1], 12000);

        // Opt-in live output: opens waveOut when a device exists, otherwise falls back to
        // the virtual clock without failing any API call. Playback stays silent here.
        reset_audio_output();
        set_audio_output_enabled(true);
        EXPECT_TRUE(is_audio_output_enabled());
        ctx.r[4] = 0u; ctx.r[5] = 64u; ctx.r[6] = 0u;
        a_reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        std::vector<int16_t> silence(64 * 2, 0);
        mem.write_block(0x0890B000u, silence.data(), silence.size() * sizeof(int16_t));
        ctx.r[4] = 0u; ctx.r[5] = 0x8000u; ctx.r[6] = 0x0890B000u;
        a_out->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 64u);
        ast = get_audio_state();
        EXPECT_TRUE(ast.output_enabled);
        // Device may be active (real waveOut) or inactive (safe virtual fallback);
        // either way the output call above succeeded and teardown must stay safe.
        EXPECT_EQ(ast.frames_queued_total, 64u);
        set_audio_output_enabled(false);
        EXPECT_TRUE(!is_audio_output_enabled());
        ast = get_audio_state();
        EXPECT_TRUE(!ast.output_enabled && !ast.device_active);
#ifndef _WIN32
        // A program with a window can be heard. (On Windows this would open a real one.)
        {
            anypsp::NativeWindow window;
            set_display_window(&window);
            EXPECT_TRUE(is_audio_output_enabled());
            set_display_window(nullptr);
            EXPECT_TRUE(!is_audio_output_enabled());
        }
#endif

        set_audio_pcm_observer(nullptr);
        reset_audio_output();
    }

    // Virtual audio, SRC and Output2 share one reservation and feed the PCM queue.
    {
        using namespace anypsp::prx;
        reset_audio_output();
        auto find = [&](const char* lib, const char* name) {
            return nids.lookup(lib, anypsp::nid::compute_nid(name));
        };
        const auto* reserve = find("sceVaudio", "sceVaudioChReserve");
        const auto* release = find("sceVaudio_driver", "sceVaudioChRelease");
        const auto* output = find("sceVaudio_driver", "sceVaudioOutputBlocking");
        const auto* src = find("sceAudio", "sceAudioSRCChReserve");
        const auto* src_out = find("sceAudio", "sceAudioSRCOutputBlocking");
        const auto* src_release = find("sceAudio", "sceAudioSRCChRelease");
        const auto* out2 = find("sceAudio", "sceAudioOutput2Reserve");
        const auto* out2_play = find("sceAudio", "sceAudioOutput2OutputBlocking");
        const auto* out2_release = find("sceAudio", "sceAudioOutput2Release");
        EXPECT_TRUE(reserve && release && output && src && src_out && src_release && out2 && out2_play && out2_release);
        ctx.r[4] = 123; ctx.r[5] = 22050; ctx.r[6] = 2;
        reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80000104u);
        ctx.r[4] = 256;
        reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = 256; ctx.r[5] = 44100; ctx.r[6] = 2;
        src->handler(&ctx);
        EXPECT_TRUE(ctx.r[2] != 0u);
        std::vector<int16_t> pcm(512, 8000), observed;
        mem.write_block(0x0890D000u, pcm.data(), pcm.size() * sizeof(int16_t));
        set_audio_pcm_observer([&](const int16_t* p, size_t frames) {
            observed.assign(p, p + frames * 2);
        });
        ctx.r[4] = 0x4000; ctx.r[5] = 0x0890D000u;
        output->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 256u);
        EXPECT_EQ(observed.size(), 1024u); // 22.05 kHz to 44.1 kHz
        EXPECT_EQ(observed[0], 4000);
        release->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = 256; ctx.r[5] = 44100; ctx.r[6] = 2;
        src->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = 0x8000; ctx.r[5] = 0x0890D000u;
        src_out->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 256u);
        reset_audio_output();
        ctx.r[4] = 256;
        out2->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = 0x8000; ctx.r[5] = 0x0890D000u;
        out2_play->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 256u);
        reset_audio_output();
        set_audio_pcm_observer(nullptr);
    }

    // Impose parameters share state with display and audio, and changes clear on read.
    {
        using namespace anypsp::prx;
        const auto* get = nids.lookup("sceImpose_driver", 0x531C9778u);
        const auto* set = nids.lookup("sceImpose_driver", 0x810FB7FBu);
        const auto* changes = nids.lookup("sceImpose_driver", 0xB415FC59u);
        const auto* reserve = nids.lookup("sceVaudio", anypsp::nid::compute_nid("sceVaudioChReserve"));
        const auto* output = nids.lookup("sceVaudio", anypsp::nid::compute_nid("sceVaudioOutputBlocking"));
        EXPECT_TRUE(get && set && changes && reserve && output);
        changes->handler(&ctx);
        ctx.r[4] = 1; ctx.r[5] = 31;
        set->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x800001FEu);
        ctx.r[4] = 3;
        get->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80000107u);
        ctx.r[4] = 2; ctx.r[5] = 2;
        set->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(get_display_brightness(), 50);
        ctx.r[4] = 2;
        get->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 2u);
        changes->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 2u);
        changes->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = 1; ctx.r[5] = 15;
        set->handler(&ctx);
        reset_audio_output();
        ctx.r[4] = 256; ctx.r[5] = 44100; ctx.r[6] = 2;
        reserve->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        std::vector<int16_t> pcm(512, 8000), observed;
        mem.write_block(0x0890D000u, pcm.data(), pcm.size() * sizeof(int16_t));
        set_audio_pcm_observer([&](const int16_t* p, size_t frames) { observed.assign(p, p + frames * 2); });
        ctx.r[4] = 0x8000; ctx.r[5] = 0x0890D000u;
        output->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 256u);
        EXPECT_EQ(observed[0], 4000);
        reset_audio_output();
        set_audio_pcm_observer(nullptr);
        ctx.r[4] = 1; ctx.r[5] = 30; set->handler(&ctx);
        ctx.r[4] = 2; ctx.r[5] = 4; set->handler(&ctx);
    }

    // sceAudioRouting_driver, sceGe_driver. SysTimerForKernel is in test_threadman_and_utility.cpp.
    {
        auto* ar_set = nids.lookup("sceAudioRouting_driver", 0x36FD8AA9u);
        auto* ar_get = nids.lookup("sceAudioRouting_driver", 0x39240E7Du);
        EXPECT_TRUE(ar_set && ar_get);
        ctx.r[4] = 2u;
        ar_set->handler(&ctx);
        ar_get->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 2u);

        auto* ge_edram = nids.lookup("sceGe_driver", 0xC576E897u);
        auto* ge_setreg = nids.lookup("sceGe_driver", 0x51C8BB60u);
        auto* ge_getreg = nids.lookup("sceGe_driver", 0xB415364Du);
        EXPECT_TRUE(ge_edram && ge_setreg && ge_getreg);
        ge_edram->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x00200000u);
        ctx.r[4] = 5u; ctx.r[5] = 0x12345678u;
        ge_setreg->handler(&ctx);
        ctx.r[4] = 5u;
        ge_getreg->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x12345678u);
    }

    // DmacManForKernel, sceCtrl_driver, UtilsForKernel
    {
        auto* dma_alloc = nids.lookup("DmacManForKernel", 0x59615199u);
        auto* dma_memcpy = nids.lookup("DmacManForKernel", 0x3FAD5844u);
        auto* dma_enq = nids.lookup("DmacManForKernel", 0x3BDEA96Cu);
        auto* dma_free = nids.lookup("DmacManForKernel", 0x745E19EFu);
        EXPECT_TRUE(dma_alloc && dma_memcpy && dma_enq && dma_free);
        const char* dma_msg = "ANYPSP_DMA";
        mem.write_block(0x0890D000u, dma_msg, 11);
        dma_alloc->handler(&ctx);
        const uint32_t op = ctx.r[2];
        EXPECT_TRUE(op >= 1u);
        ctx.r[4] = op; ctx.r[5] = 0x0890D100u; ctx.r[6] = 0x0890D000u; ctx.r[7] = 11u;
        dma_memcpy->handler(&ctx);
        ctx.r[4] = op;
        dma_enq->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(mem.read_cstr(0x0890D100u, 32), "ANYPSP_DMA");
        ctx.r[4] = op;
        dma_free->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);

        auto* ctrl_setk = nids.lookup("sceCtrl_driver", 0xA88E8D22u);
        auto* ctrl_getk = nids.lookup("sceCtrl_driver", 0xB7CEAED4u);
        EXPECT_TRUE(ctrl_setk && ctrl_getk);
        ctx.r[4] = 0x0040u; ctx.r[5] = 0x00FFu;
        ctrl_setk->handler(&ctx);
        ctx.r[4] = 0x0890D200u; ctx.r[5] = 0x0890D204u;
        ctrl_getk->handler(&ctx);
        EXPECT_EQ(mem.read_u32(0x0890D200u), 0x0040u);
        EXPECT_EQ(mem.read_u32(0x0890D204u), 0x00FFu);

        auto* gpo_mask = nids.lookup("UtilsForKernel", 0x95035FEFu);
        auto* gpo_set = nids.lookup("UtilsForKernel", 0x6AD345D7u);
        auto* gpo_get = nids.lookup("UtilsForKernel", 0xAF3616C0u);
        EXPECT_TRUE(gpo_mask && gpo_set && gpo_get);
        ctx.r[4] = 0x0Fu;
        gpo_mask->handler(&ctx);
        ctx.r[4] = 0xAAu;
        gpo_set->handler(&ctx);
        gpo_get->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x0Au);

        auto* sha_init = nids.lookup("UtilsForKernel", 0xF8FCD5BAu);
        auto* sha_upd = nids.lookup("UtilsForKernel", 0x346F6DA8u);
        auto* sha_res = nids.lookup("UtilsForKernel", 0x585F1C09u);
        EXPECT_TRUE(sha_init && sha_upd && sha_res);
        mem.write_block(0x0890D300u, "abc", 3);
        ctx.r[4] = 0x0890D340u;
        sha_init->handler(&ctx);
        ctx.r[4] = 0x0890D340u; ctx.r[5] = 0x0890D300u; ctx.r[6] = 3u;
        sha_upd->handler(&ctx);
        ctx.r[4] = 0x0890D340u; ctx.r[5] = 0x0890D380u;
        sha_res->handler(&ctx);
        const auto expected_sha = anypsp::nid::sha1("abc");
        uint8_t got_sha[20]{};
        mem.read_block(0x0890D380u, got_sha, 20);
        for (size_t i = 0; i < 20; ++i) EXPECT_EQ(got_sha[i], expected_sha[i]);
    }

    // Wave A: sceGpio_driver, sceIdStorage_driver, KDebugForKernel, LoadCoreForKernel
    {
        auto* gpio_set = nids.lookup("sceGpio_driver", 0x310F0CCFu);
        auto* gpio_read = nids.lookup("sceGpio_driver", 0x4250D44Au);
        auto* gpio_clr = nids.lookup("sceGpio_driver", 0x103C3EB2u);
        EXPECT_TRUE(gpio_set && gpio_read && gpio_clr);
        ctx.r[4] = 0x55u;
        gpio_set->handler(&ctx);
        gpio_read->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x55u);
        ctx.r[4] = 0x0Fu;
        gpio_clr->handler(&ctx);
        gpio_read->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x50u);

        auto* ids_leaf_sz = nids.lookup("sceIdStorage_driver", 0xEB830733u);
        auto* ids_create = nids.lookup("sceIdStorage_driver", 0x08A471A6u);
        auto* ids_write = nids.lookup("sceIdStorage_driver", 0x1FA4D135u);
        auto* ids_read = nids.lookup("sceIdStorage_driver", 0xEB00C509u);
        auto* ids_del = nids.lookup("sceIdStorage_driver", 0x2C97AB36u);
        EXPECT_TRUE(ids_leaf_sz && ids_create && ids_write && ids_read && ids_del);
        ids_leaf_sz->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 512u);
        ctx.r[4] = 0x0041u;
        ids_create->handler(&ctx);
        std::vector<uint8_t> leaf(512, 0x3Cu);
        mem.write_block(0x0890E000u, leaf.data(), 512);
        ctx.r[4] = 0x0041u; ctx.r[5] = 0x0890E000u;
        ids_write->handler(&ctx);
        ctx.r[4] = 0x0041u; ctx.r[5] = 0x0890E400u;
        ids_read->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        EXPECT_EQ(mem.read_u8(0x0890E400u), 0x3Cu);
        ctx.r[4] = 0x0041u;
        ids_del->handler(&ctx);

        auto* dip_set = nids.lookup("KDebugForKernel", 0x5282DD5Eu);
        auto* dip_get = nids.lookup("KDebugForKernel", 0x24C32559u);
        auto* dip_clr = nids.lookup("KDebugForKernel", 0xEE75658Du);
        EXPECT_TRUE(dip_set && dip_get && dip_clr);
        ctx.r[4] = 7u;
        dip_set->handler(&ctx);
        dip_get->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 1u);
        dip_clr->handler(&ctx);
        dip_get->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
    }

    // Wave B: InitForKernel, ThreadManForKernel KTLS, sceSysreg_driver
    {
        auto* init_api = nids.lookup("InitForKernel", 0x7A2333ADu);
        EXPECT_TRUE(init_api != nullptr);
        init_api->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x141u);

        auto* ktls_alloc = nids.lookup("ThreadManForKernel", 0x04E72261u);
        auto* ktls_get = nids.lookup("ThreadManForKernel", 0xA249EAAEu);
        auto* ktls_free = nids.lookup("ThreadManForKernel", 0xD198B811u);
        EXPECT_TRUE(ktls_alloc && ktls_get && ktls_free);
        ktls_alloc->handler(&ctx);
        const uint32_t kid = ctx.r[2];
        EXPECT_TRUE(kid >= 1u);
        ctx.r[4] = kid;
        ktls_get->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ktls_free->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);

        auto* cpu_freq = nids.lookup("sceSysreg_driver", 0x0EA487FAu);
        auto* set_bus = nids.lookup("sceSysreg_driver", 0x136E8F5Au);
        auto* pll_base = nids.lookup("sceSysreg_driver", 0x53A6838Bu);
        EXPECT_TRUE(cpu_freq && set_bus && pll_base);
        cpu_freq->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 222u);
        ctx.r[4] = 166u;
        set_bus->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        pll_base->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 333u);
    }

    // Wave C: SysMemForKernel, InterruptManagerForKernel, sceSyscon_driver
    {
        auto* sm_ms32 = nids.lookup("SysMemForKernel", 0x2F808748u);
        auto* sm_mmv = nids.lookup("SysMemForKernel", 0x1C4B1713u);
        EXPECT_TRUE(sm_ms32 && sm_mmv);
        ctx.r[4] = 0x0890E800u; ctx.r[5] = 0xCAFEBABEu; ctx.r[6] = 16u;
        sm_ms32->handler(&ctx);
        EXPECT_EQ(mem.read_u32(0x0890E80Cu), 0xCAFEBABEu);
        ctx.r[4] = 0x0890E820u; ctx.r[5] = 0x0890E800u; ctx.r[6] = 16u;
        sm_mmv->handler(&ctx);
        EXPECT_EQ(mem.read_u32(0x0890E82Cu), 0xCAFEBABEu);

        auto* intr_susp = nids.lookup("InterruptManagerForKernel", 0x750E2507u);
        auto* intr_res = nids.lookup("InterruptManagerForKernel", 0x494D6D2Bu);
        EXPECT_TRUE(intr_susp && intr_res);
        intr_susp->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 1u);
        ctx.r[4] = 1u;
        intr_res->handler(&ctx);

        auto* sc_pwr = nids.lookup("sceSyscon_driver", 0x09721F7Fu);
        auto* sc_key = nids.lookup("sceSyscon_driver", 0x34C36FF9u);
        EXPECT_TRUE(sc_pwr && sc_key);
        sc_pwr->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0x80u);
        ctx.r[4] = 0x0890E900u;
        sc_key->handler(&ctx);
        EXPECT_EQ(mem.read_u32(0x0890E900u), 0xFFFFFFFFu);
    }

    // Cooperative fiber scheduler: Win32 fibers, POSIX ucontext (inline fallback elsewhere)
    {
        anypsp::Scheduler sched;
        std::vector<int> trace;
        sched.spawn_fiber("fiber_a", [&]() {
            trace.push_back(1);
            sched.yield_current();
            trace.push_back(3);
        });
        sched.spawn_fiber("fiber_b", [&]() {
            trace.push_back(2);
            sched.yield_current();
            trace.push_back(4);
        });
        sched.run_all_fibers();
        EXPECT_EQ(trace.size(), static_cast<size_t>(4));
#if defined(_WIN32) || defined(__unix__) || defined(__APPLE__)
        // Win32 CreateFiber/SwitchToFiber and POSIX ucontext swapcontext must truly
        // interleave A -> B -> A -> B; the inline fallback runs A to completion first.
        EXPECT_EQ(trace[0], 1);
        EXPECT_EQ(trace[1], 2);
        EXPECT_EQ(trace[2], 3);
        EXPECT_EQ(trace[3], 4);
#endif
    }

    // Real scePaf stdlib, wide-string, heap & math (promoted Yellow -> Green)
    {
        auto* p_strlen = nids.lookup("scePaf", 0xCA79D58Bu);
        auto* p_strcat = nids.lookup("scePaf", 0x26168DD3u);
        auto* p_wcslen = nids.lookup("scePaf", 0xFD4C9F47u);
        auto* p_sqrtf = nids.lookup("scePaf", 0x09F5941Eu);
        auto* p_atoi = nids.lookup("scePaf", 0x6C234A6Au);
        auto* p_calloc = nids.lookup("scePaf", 0xCE699963u);
        EXPECT_TRUE(p_strlen && p_strcat && p_wcslen && p_sqrtf && p_atoi && p_calloc);

        mem.write_block(0x0890F000u, "Any", 4);
        mem.write_block(0x0890F040u, "PSP", 4);
        ctx.r[4] = 0x0890F000u; ctx.r[5] = 0x0890F040u;
        p_strcat->handler(&ctx);
        EXPECT_EQ(mem.read_cstr(0x0890F000u, 32), "AnyPSP");
        p_strlen->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 6u);

        mem.write_u16(0x0890F080u, 'H'); mem.write_u16(0x0890F082u, 'i'); mem.write_u16(0x0890F084u, 0);
        ctx.r[4] = 0x0890F080u;
        p_wcslen->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 2u);

        mem.write_block(0x0890F0C0u, "-42", 4);
        ctx.r[4] = 0x0890F0C0u;
        p_atoi->handler(&ctx);
        EXPECT_EQ(static_cast<int32_t>(ctx.r[2]), -42);

        ctx.f[12] = 9.0f;
        p_sqrtf->handler(&ctx);
        EXPECT_EQ(ctx.f[0], 3.0f);

        ctx.r[4] = 4u; ctx.r[5] = 8u;
        p_calloc->handler(&ctx);
        EXPECT_TRUE(ctx.r[2] >= 0x09A00000u);
        EXPECT_EQ(mem.read_u32(ctx.r[2]), 0u);

        auto* c_u8u16 = nids.lookup("scePaf", 0x00D1378Fu);
        auto* c_u16u8 = nids.lookup("scePaf", 0x41B724A5u);
        auto* c_valid = nids.lookup("scePaf", 0xD2B18485u);
        EXPECT_TRUE(c_u8u16 && c_u16u8 && c_valid);
        mem.write_block(0x0890F200u, "PSP", 4);
        ctx.r[4] = 0x0890F220u; ctx.r[5] = 16u; ctx.r[6] = 0x0890F200u;
        c_u8u16->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 3u);
        ctx.r[4] = 0x0890F260u; ctx.r[5] = 16u; ctx.r[6] = 0x0890F220u;
        c_u16u8->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 3u);
        EXPECT_EQ(mem.read_cstr(0x0890F260u, 16), "PSP");
        ctx.r[4] = 0xD800u;
        c_valid->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        ctx.r[4] = 0x0041u;
        c_valid->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 1u);
    }

    // Scissor-aware fill_rect, textured GU_SPRITES, GU_VERTEX_8BIT & sceGeListUpdateStallAddr
    {
        // 1. Scissor clipping in fill_rect
        anypsp::gpu::SoftwareGeBackend sr(32, 32);
        sr.clear(0xFF000000u);
        sr.set_scissor(4, 4, 11, 11);
        sr.fill_rect(0, 0, 32, 32, 0xFF00FF00u);
        EXPECT_EQ(sr.get_pixel(3, 3), 0xFF000000u);
        EXPECT_EQ(sr.get_pixel(4, 4), 0xFF00FF00u);
        EXPECT_EQ(sr.get_pixel(11, 11), 0xFF00FF00u);
        EXPECT_EQ(sr.get_pixel(12, 12), 0xFF000000u);

        // 2. Textured GU_SPRITES with vertex-color modulation (2x2 RGBA8888 texture)
        const uint32_t tex[6] = {0xFF0000FFu, 0xFF00FF00u, 0, 0, 0xFFFF0000u, 0xFFFFFFFFu};
        mem.write_block(0x0890F400u, tex, sizeof(tex));
        struct TexSpriteVert { float u, v; uint32_t color; float x, y, z; };
        const TexSpriteVert sverts[2] = {
            {0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f, 0.0f},
            {1.0f, 1.0f, 0xFF808080u, 20.0f, 20.0f, 0.0f},
        };
        mem.write_block(0x0890F500u, sverts, sizeof(sverts));
        const std::vector<uint32_t> sprite_dl = {
            0x10080000u, // BASE = 0x08000000
            0x1200019Fu, // VTYPE = f32 UV + 8888 color + f32 pos
            0xA090F400u, // TEXADDR0
            0xA8080002u, // TEXBUFWIDTH0 (high nibble 8, width 2, but rows take at least 16 bytes)
            0xB8000101u, // TEXSIZE0 (2x2)
            0xC3000003u, // TEXFORMAT = RGBA8888
            0xC7000101u, // TEXWRAP = clamp S & T
            0x1E000001u, // TEXTUREMAPENABLE = 1
            0x0190F500u, // VADDR
            0x04060002u, // PRIM GU_SPRITES, 2 verts
            0x0F000000u, // FINISH
            0x0C000000u, // END
        };
        mem.write_block(0x0890F600u, sprite_dl.data(), sprite_dl.size() * sizeof(uint32_t));
        anypsp::gpu::SoftwareGeBackend ts(32, 32);
        ts.set_memory_reader([&](uint32_t a) { return mem.read_u32(a); });
        ts.clear(0xFF000000u);
        anypsp::gpu::parse_ge_display_list(0x0890F600u, 0, [&](uint32_t a) { return mem.read_u32(a); }, ts);
        EXPECT_EQ(ts.get_pixel(2, 2), 0xFF000080u);   // red * 0x80
        EXPECT_EQ(ts.get_pixel(18, 2), 0xFF008000u);  // green * 0x80
        EXPECT_EQ(ts.get_pixel(2, 18), 0xFF800000u);  // blue * 0x80
        EXPECT_EQ(ts.get_pixel(18, 18), 0xFF808080u); // white * 0x80

        // 3. GU_VERTEX_8BIT (pos_fmt == 1) signed int8 positions
        struct V8 { uint32_t color; int8_t x, y, z, pad; };
        const V8 v8 = {0xFF112233u, 5, 7, 0, 0};
        mem.write_block(0x0890F700u, &v8, sizeof(v8));
        const std::vector<uint32_t> v8_dl = {
            0x10080000u,
            0x1280009Cu, // through | col=8888 (7<<2=0x1C) | pos=s8 (1<<7=0x80)
            0x0190F700u,
            0x04000001u, // GU_POINTS, 1 vert
            0x0F000000u,
            0x0C000000u,
        };
        mem.write_block(0x0890F740u, v8_dl.data(), v8_dl.size() * sizeof(uint32_t));
        anypsp::gpu::SoftwareGeBackend b8(16, 16);
        b8.set_memory_reader([&](uint32_t a) { return mem.read_u32(a); });
        b8.clear(0xFF000000u);
        anypsp::gpu::parse_ge_display_list(0x0890F740u, 0, [&](uint32_t a) { return mem.read_u32(a); }, b8);
        EXPECT_EQ(b8.get_pixel(5, 7), 0xFF112233u);

        // 4. Incremental sceGeListEnQueue(list==stall) + sceGeListUpdateStallAddr
        auto* ge_enq_inc = nids.lookup("sceGe_user", anypsp::nid::compute_nid("sceGeListEnQueue"));
        auto* ge_upd = nids.lookup("sceGe_user", anypsp::nid::compute_nid("sceGeListUpdateStallAddr"));
        auto* disp_fb = nids.lookup("sceDisplay", anypsp::nid::compute_nid("sceDisplaySetFrameBuf"));
        EXPECT_TRUE(ge_enq_inc && ge_upd && disp_fb);
        ctx.r[4] = 0x04000000u; ctx.r[5] = 512u; ctx.r[6] = 3u; ctx.r[7] = 0u;
        disp_fb->handler(&ctx);
        const uint32_t list_base = 0x0890F800u;
        ctx.r[4] = list_base; ctx.r[5] = list_base; // list == stall!
        ge_enq_inc->handler(&ctx);
        const uint32_t qid = ctx.r[2];
        EXPECT_TRUE(qid >= 1u);
        struct ColorPos { uint32_t color; int16_t x, y, z, pad; };
        const ColorPos rect[2] = {{0xFF445566u, 2, 2, 0, 0}, {0xFF445566u, 10, 10, 0, 0}};
        mem.write_block(0x0890F880u, rect, sizeof(rect));
        const std::vector<uint32_t> inc_dl = {
            0x10080000u,
            0x1280011Cu, // through | col=8888 (0x1C) | pos=s16 (2<<7=0x100)
            0x0190F880u,
            0x04060002u, // GU_SPRITES, 2 verts
            0x0F000000u,
            0x0C000000u,
        };
        mem.write_block(list_base, inc_dl.data(), inc_dl.size() * sizeof(uint32_t));
        ctx.r[4] = qid; ctx.r[5] = list_base + static_cast<uint32_t>(inc_dl.size() * 4u);
        ge_upd->handler(&ctx);
        EXPECT_EQ(ctx.r[2], 0u);
        // Must have flushed rendered pixel back to guest VRAM 0x04000000!
        EXPECT_EQ(mem.read_u32(0x04000000u + (4u * 512u + 4u) * 4u), 0xFF445566u);
    }

    // VFPU vpfxt constant prefix (1/2, 2, 1)
    {
        ctx.vf.fill(0.0f);
        ctx.vf[0] = 60.0f; // S000
        // opcode 0x37, sub=1 -> 0xDD000000 | imm24; bit 12=cst[0], bits 0-1=swz[0]
        anypsp::interpret_one(&ctx, 0xDD001003u, 0x08903040u); // vpfxt 1/2
        anypsp::interpret_one(&ctx, 0x64000000u, 0x08903044u); // vmul.s S000, S000, S000
        EXPECT_EQ(ctx.vf[0], 30.0f);

        ctx.vf[0] = 5.0f;
        anypsp::interpret_one(&ctx, 0xDD001002u, 0x08903048u); // vpfxt 2
        anypsp::interpret_one(&ctx, 0x64000000u, 0x0890304Cu); // vmul.s S000, S000, S000
        EXPECT_EQ(ctx.vf[0], 10.0f);

        ctx.vf[0] = 0.0f;
        anypsp::interpret_one(&ctx, 0xDD001001u, 0x08903050u); // vpfxt 1
        anypsp::interpret_one(&ctx, 0x60800000u, 0x08903054u); // vsub.s S000, S000, S000
        EXPECT_EQ(ctx.vf[0], -1.0f);
    }

    // AudioVisualizer FFT & VSH visualizer rendering (WaveRibbon, SpectrumBars, Oscilloscope)
    {
        anypsp::audio::AudioVisualizer vis;
        std::vector<int16_t> tone_lo(256 * 2, 0);
        // Bin 4 sine wave (low frequency / bass)
        for (size_t i = 0; i < 256; ++i) {
            const float sv = std::sin(6.2831853f * 4.0f * static_cast<float>(i) / 256.0f);
            const int16_t s = static_cast<int16_t>(sv * 28000.0f);
            tone_lo[i * 2] = s;
            tone_lo[i * 2 + 1] = s;
        }
        vis.push_pcm_stereo_i16(tone_lo.data(), 256);
        vis.analyze();
        EXPECT_EQ(vis.peak_bin(), 4u);
        EXPECT_TRUE(vis.rms_energy() > 0.5f);
        EXPECT_TRUE(vis.bass_energy() > vis.treble_energy());

        // High-frequency sine wave at bin 48
        std::vector<int16_t> tone_hi(256 * 2, 0);
        for (size_t i = 0; i < 256; ++i) {
            const float sv = std::sin(6.2831853f * 48.0f * static_cast<float>(i) / 256.0f);
            const int16_t s = static_cast<int16_t>(sv * 28000.0f);
            tone_hi[i * 2] = s;
            tone_hi[i * 2 + 1] = s;
        }
        vis.push_pcm_stereo_i16(tone_hi.data(), 256);
        vis.analyze();
        EXPECT_EQ(vis.peak_bin(), 48u);
        EXPECT_TRUE(vis.treble_energy() > vis.bass_energy());

        // Spectrum decay when fed silence
        const auto bands_before = vis.spectrum_bands(16);
        std::vector<int16_t> silence(256 * 2, 0);
        vis.push_pcm_stereo_i16(silence.data(), 256);
        vis.analyze();
        const auto bands_after = vis.spectrum_bands(16);
        EXPECT_EQ(bands_after.size(), 16u);
        EXPECT_TRUE(vis.rms_energy() < 0.001f);
        EXPECT_TRUE(bands_after[12] < bands_before[12] || bands_before[12] == 0.0f);

        // Render all 3 VSH visualizer modes into 480x272 RGBA8888
        vis.push_pcm_stereo_i16(tone_lo.data(), 256);
        vis.analyze();
        std::vector<uint32_t> fb;
        anypsp::audio::render_vsh_visualizer(fb, 480, 272, vis, 1.25f, anypsp::audio::VisualizerMode::WaveRibbon);
        EXPECT_EQ(fb.size(), 480u * 272u);
        EXPECT_TRUE(fb[272 * 240 + 136] != 0u);
        anypsp::audio::render_vsh_visualizer(fb, 480, 272, vis, 1.25f, anypsp::audio::VisualizerMode::SpectrumBars);
        EXPECT_TRUE(fb[272 * 240 + 136] != 0u);
        anypsp::audio::render_vsh_visualizer(fb, 480, 272, vis, 1.25f, anypsp::audio::VisualizerMode::Oscilloscope);
        EXPECT_TRUE(fb[272 * 240 + 136] != 0u);
    }

    // Trace-driven VSH NID catalog: hardware NIDs observed in a real VSH trace
    // (PSPLibDoc 6.60/6.61) are re-keyed onto existing handlers. Driver libraries
    // export the same APIs under NIDs that are NOT SHA-1(symbol_name).
    {
        // 1. sceCtrl_driver 0xBE30CED0 (sceCtrlReadBufferPositive) aliases the real sceCtrl handler.
        auto* ctrl_user = nids.lookup("sceCtrl", anypsp::nid::compute_nid("sceCtrlReadBufferPositive"));
        auto* ctrl_drv = nids.lookup("sceCtrl_driver", 0xBE30CED0u);
        EXPECT_TRUE(ctrl_user && ctrl_drv);
        if (ctrl_user && ctrl_drv) {
            EXPECT_TRUE(ctrl_drv->handler == ctrl_user->handler);
            EXPECT_TRUE(ctrl_drv->implemented);
            EXPECT_EQ(ctrl_drv->name, "sceCtrlReadBufferPositive");
            mem.write_u32(0x0890FC00u + 4u, 0u);
            ctx.r[4] = 0x0890FC00u; ctx.r[5] = 1u;
            ctrl_drv->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            EXPECT_EQ(mem.read_u32(0x0890FC00u + 4u), anypsp::prx::get_ctrl_buttons());
        }

        // 2. sceCtrl_driver sampling-mode set/get keep state through their real hardware NIDs.
        auto* ctrl_set_mode = nids.lookup("sceCtrl_driver", 0xF6E94EA3u);
        auto* ctrl_get_mode = nids.lookup("sceCtrl_driver", 0xF8EC18BDu);
        EXPECT_TRUE(ctrl_set_mode && ctrl_get_mode);
        if (ctrl_set_mode && ctrl_get_mode) {
            EXPECT_EQ(ctrl_set_mode->name, "sceCtrlSetSamplingMode");
            EXPECT_EQ(ctrl_get_mode->name, "sceCtrlGetSamplingMode");
            ctx.r[4] = 0u; ctrl_set_mode->handler(&ctx); // reset -> previous value returned
            ctx.r[4] = 1u; ctrl_set_mode->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            mem.write_u32(0x0890FC10u, 0u);
            ctx.r[4] = 0x0890FC10u;
            ctrl_get_mode->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            EXPECT_EQ(mem.read_u32(0x0890FC10u), 1u);
            ctx.r[4] = 0u; ctrl_set_mode->handler(&ctx);
        }

        // 3. sceAudio_driver / sceGe_driver hardware NIDs alias the stateful user-mode handlers.
        auto* audio_set_freq_user = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioSetFrequency"));
        auto* audio_set_freq_drv = nids.lookup("sceAudio_driver", 0x4A0FE97Du);
        EXPECT_TRUE(audio_set_freq_user && audio_set_freq_drv &&
                    audio_set_freq_drv->handler == audio_set_freq_user->handler);
        auto* audio_src_user = nids.lookup("sceAudio", anypsp::nid::compute_nid("sceAudioSRCChReserve"));
        auto* audio_src_drv = nids.lookup("sceAudio_driver", 0x837701CCu);
        EXPECT_TRUE(audio_src_user && audio_src_drv && audio_src_drv->handler == audio_src_user->handler);
        auto* ge_sync_user = nids.lookup("sceGe_user", anypsp::nid::compute_nid("sceGeDrawSync"));
        auto* ge_sync_drv = nids.lookup("sceGe_driver", 0x1F6B3C34u);
        EXPECT_TRUE(ge_sync_user && ge_sync_drv && ge_sync_drv->handler == ge_sync_user->handler);
        auto* ge_list_sync_user = nids.lookup("sceGe_user", anypsp::nid::compute_nid("sceGeListSync"));
        auto* ge_list_sync_drv = nids.lookup("sceGe_driver", 0x4B9554EBu);
        EXPECT_TRUE(ge_list_sync_user && ge_list_sync_drv &&
                    ge_list_sync_drv->handler == ge_list_sync_user->handler);

        // 4. sceUmd state (drive status / error status) works through the trace-observed NIDs.
        auto* umd_set_status = nids.lookup("sceUmd", 0x982272FEu);
        auto* umd_get_status = nids.lookup("sceUmd", 0xB7BF4C31u);
        auto* umd_set_error = nids.lookup("sceUmd", 0x07E98AF8u);
        auto* umd_get_error = nids.lookup("sceUmd", 0x666580EAu);
        auto* umd_clear_status = nids.lookup("sceUmd", 0x6EDF57F1u);
        EXPECT_TRUE(umd_set_status && umd_get_status && umd_clear_status && umd_set_error && umd_get_error);
        if (umd_set_status && umd_get_status && umd_clear_status && umd_set_error && umd_get_error) {
            ctx.r[4] = 0xFFFFFFFFu; umd_clear_status->handler(&ctx); // setting only adds bits (uOFW mediaman)
            ctx.r[4] = 0x12u; umd_set_status->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            umd_get_status->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x12u);
            ctx.r[4] = 0x1234u; umd_set_error->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            umd_get_error->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x1234u);
            // Restore defaults for other tests.
            ctx.r[4] = 0x32u; umd_set_status->handler(&ctx);
            ctx.r[4] = 0u; umd_set_error->handler(&ctx);
        }

        // 5. Kernel/driver name->handler aliasing: sceSysregAvcResetEnable real NID -> SHA-1-keyed handler.
        auto* sysreg_old = nids.lookup("sceSysreg_driver", anypsp::nid::compute_nid("sceSysregAvcResetEnable"));
        auto* sysreg_real = nids.lookup("sceSysreg_driver", 0x0AE8E549u);
        EXPECT_TRUE(sysreg_old && sysreg_real && sysreg_real->handler == sysreg_old->handler);
        EXPECT_TRUE(sysreg_real && sysreg_real->implemented);
        EXPECT_EQ(sysreg_real ? sysreg_real->name : "", "sceSysregAvcResetEnable");

        // 6. Cataloged-but-pending trace NIDs: registered with libdoc names, honestly not implemented.
        auto* paf_pending = nids.lookup("scePaf", 0x0929EF0Du);
        EXPECT_TRUE(paf_pending);
        if (paf_pending) {
            EXPECT_TRUE(!paf_pending->implemented);
            EXPECT_EQ(paf_pending->name, "scePaf_0929EF0D");
            EXPECT_TRUE(paf_pending->handler != nullptr);
            ctx.r[2] = 0u;
            paf_pending->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x8002013Cu);
        }
    }

    // Stateful VSH hardware / kernel driver layer (sceSyscon_driver + SysMemForKernel)
    // reached through the hardware NIDs from the trace catalog.
    {
        auto* volt = nids.lookup("sceSyscon_driver", 0xA7DB34BBu); // sceSysconBatteryGetVolt
        auto* elec = nids.lookup("sceSyscon_driver", 0x483088B0u); // sceSysconBatteryGetElec
        auto* full = nids.lookup("sceSyscon_driver", 0x4C871BEAu); // sceSysconBatteryGetFullCap
        auto* temp = nids.lookup("sceSyscon_driver", 0xCE8B6633u); // sceSysconBatteryGetTemp
        auto* ac = nids.lookup("sceSyscon_driver", 0xA3406117u);   // sceSysconIsAcSupplied
        auto* supply = nids.lookup("sceSyscon_driver", 0x22240B41u); // sceSysconGetPowerSupplyStatus
        auto* hold = nids.lookup("sceSyscon_driver", 0x01792223u); // sceSysconGetHoldSwitch
        EXPECT_TRUE(volt && elec && full && temp && ac && supply && hold);
        if (volt && elec && full && temp && ac && supply && hold) {
            EXPECT_EQ(volt->name, "sceSysconBatteryGetVolt");
            EXPECT_TRUE(volt->implemented);
            volt->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 4020u);
            elec->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1620u); // 90% of 1800 mAh
            full->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1800u);
            temp->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 28u);
            ac->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            supply->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x80u);
            hold->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
        }
        // WLAN power control and alarm callback are stateful through hardware NIDs.
        auto* wlan_ctrl = nids.lookup("sceSyscon_driver", 0x48448373u); // sceSysconCtrlWlanPower
        auto* wlan_status = nids.lookup("sceSyscon_driver", 0x7216917Fu); // sceSysconGetWlanPowerStatus
        auto* wlan_get_ctrl = nids.lookup("sceSyscon_driver", 0xB5B06B81u); // sceSysconGetWlanPowerCtrl
        auto* alarm_cb = nids.lookup("sceSyscon_driver", 0x2B7A0D32u); // sceSysconSetAlarmCallback
        auto* alarmed = nids.lookup("sceSyscon_driver", 0xC8DB7B74u); // sceSysconIsAlarmed
        EXPECT_TRUE(wlan_ctrl && wlan_status && wlan_get_ctrl && alarm_cb && alarmed);
        if (wlan_ctrl && wlan_status && wlan_get_ctrl && alarm_cb && alarmed) {
            ctx.r[4] = 1u;
            wlan_ctrl->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            wlan_status->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            wlan_get_ctrl->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            alarmed->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = 0x0890FD00u;
            alarm_cb->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            alarmed->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            ctx.r[4] = 0u;
            wlan_ctrl->handler(&ctx);
        }

        // SysMemForKernel UID objects, types, and partition heap state through
        // the hardware NIDs observed in the VSH trace.
        auto* create_type = nids.lookup("SysMemForKernel", 0x034129FBu); // sceKernelCreateUIDtype
        auto* create_uid = nids.lookup("SysMemForKernel", 0x0A34C078u);  // sceKernelCreateUID
        auto* get_name = nids.lookup("SysMemForKernel", anypsp::nid::compute_nid("sceKernelGetUIDname"));
        auto* rename_uid = nids.lookup("SysMemForKernel", 0xA7622297u);  // sceKernelRenameUID
        auto* is_kind = nids.lookup("SysMemForKernel", 0xFFC63884u);     // sceKernelIsKindOf
        auto* delete_uid = nids.lookup("SysMemForKernel", 0x361F0F88u);  // sceKernelDeleteUID
        EXPECT_TRUE(create_type && create_uid && get_name && rename_uid && is_kind && delete_uid);
        if (create_type && create_uid && get_name && rename_uid && is_kind && delete_uid) {
            ctx.r[4] = 0u; // unnamed UID type
            create_type->handler(&ctx);
            const uint32_t type_id = ctx.r[2];
            EXPECT_TRUE(type_id != 0u);

            mem.write_block(0x0890FE00u, "vshobj", 7);
            ctx.r[4] = type_id;
            ctx.r[5] = 0x0890FE00u;
            create_uid->handler(&ctx);
            const uint32_t uid = ctx.r[2];
            EXPECT_TRUE(uid >= 100u);

            // Query the object name.
            ctx.r[4] = uid;
            ctx.r[5] = 0x0890FE40u;
            ctx.r[6] = 32u;
            get_name->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            EXPECT_EQ(mem.read_cstr(0x0890FE40u, 32), std::string("vshobj"));

            // Rename and re-query.
            mem.write_block(0x0890FE80u, "renamed", 8);
            ctx.r[4] = uid;
            ctx.r[5] = 0x0890FE80u;
            rename_uid->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = uid;
            ctx.r[5] = 0x0890FE40u;
            ctx.r[6] = 32u;
            get_name->handler(&ctx);
            EXPECT_EQ(mem.read_cstr(0x0890FE40u, 32), std::string("renamed"));

            // Type check and deletion.
            ctx.r[4] = uid;
            ctx.r[5] = type_id;
            is_kind->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 1u);
            ctx.r[5] = 0x7777u;
            is_kind->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            ctx.r[4] = uid;
            delete_uid->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            delete_uid->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x800200D8u);
        }

        // The total is the size of the partition, not of all memory (uOFW partition.c).
        auto* user_total = nids.lookup("SysMemUserForUser", 0xACBD88CAu);      // sceKernelTotalMemSize
        auto* partition_total = nids.lookup("SysMemForKernel", 0x53D50AC2u);   // sceKernelPartitionTotalMemSize
        EXPECT_TRUE(user_total && partition_total);
        if (user_total && partition_total) {
            user_total->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x01800000u);
            ctx.r[4] = 2u;
            partition_total->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x01800000u);
            ctx.r[4] = 1u;
            partition_total->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x00300000u);
            ctx.r[4] = 99u;
            partition_total->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x800200D6u);
        }
        // These exist on a PSP, but only return an error (uOFW stdio.c).
        for (const char* name : {"sceKernelStdioOpen", "sceKernelStdioClose", "sceKernelStdioRead",
                                 "sceKernelStdioWrite", "sceKernelStdioLseek"}) {
            auto* stdio = nids.lookup("StdioForUser", anypsp::nid::compute_nid(name));
            EXPECT_TRUE(stdio != nullptr);
            if (!stdio) continue;
            ctx.r[4] = 1u; ctx.r[5] = 0u; ctx.r[6] = 0u;
            stdio->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x80020001u);
        }

        auto* alloc = nids.lookup("SysMemForKernel", 0x7158CE7Eu);       // sceKernelAllocPartitionMemory
        auto* max_free = nids.lookup("SysMemForKernel", anypsp::nid::compute_nid("sceKernelMaxFreeMemSize"));
        auto* set_status = nids.lookup("SysMemForKernel", 0x521AC5A4u);  // sceKernelSetSystemStatus
        auto* get_status = nids.lookup("SysMemForKernel", 0x36C503A9u);  // sceKernelGetSystemStatus
        auto* rng = nids.lookup("SysMemForKernel", 0x4A325AA0u); // sceKernelGetInitialRandomValue
        EXPECT_TRUE(alloc && max_free && set_status && get_status && rng);
        if (alloc && max_free && set_status && get_status && rng) {
            max_free->handler(&ctx);
            const uint32_t before = ctx.r[2];
            ctx.r[4] = 2u; ctx.r[5] = 0x0890FF00u; ctx.r[6] = 0u; ctx.r[7] = 0x1000u;
            alloc->handler(&ctx);
            const uint32_t block_uid = ctx.r[2];
            EXPECT_TRUE(block_uid >= 0x1000u);
            max_free->handler(&ctx);
            EXPECT_EQ(ctx.r[2], before - 0x1000u);

            ctx.r[4] = 0x00030003u;
            set_status->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0u);
            get_status->handler(&ctx);
            EXPECT_EQ(ctx.r[2], 0x00030003u);
            ctx.r[4] = 0x00020001u;
            set_status->handler(&ctx);

            rng->handler(&ctx);
            const uint32_t r1 = ctx.r[2];
            rng->handler(&ctx);
            const uint32_t r2 = ctx.r[2];
            EXPECT_TRUE(r1 != 0u && r2 != 0u && r1 != r2);
        }

        // Wave 2: Syscon power rails, AD channels, callbacks through export NIDs.
        {
            auto* hp = nids.lookup("sceSyscon_driver", 0x2D6F2728u);      // sceSysconGetHPConnect
            auto* bt_ctrl = nids.lookup("sceSyscon_driver", 0x3032943Au); // sceSysconGetBtPowerCtrl
            auto* bt_set = nids.lookup("sceSyscon_driver", 0x7E3A82AFu);  // sceSysconCtrlBtPower (export)
            auto* pwr_sw = nids.lookup("sceSyscon_driver", 0x47C04A04u);  // sceSysconGetPowerSwitch (export)
            auto* cap = nids.lookup("sceSyscon_driver", 0x3E16A759u);     // sceSysconBatteryGetCap (export)
            auto* v_ad = nids.lookup("sceSyscon_driver", 0x2B6BA4ABu);    // sceSysconBatteryGetVoltAD (export)
            auto* ts = nids.lookup("sceSyscon_driver", 0x862A93DEu);      // _sceSysconGetBaryonTimeStamp
            auto* gs_w = nids.lookup("sceSyscon_driver", 0xA2DAACB4u);    // sceSysconWriteGSensorReg
            auto* gs_r = nids.lookup("sceSyscon_driver", 0xD1216838u);    // sceSysconReadGSensorReg
            EXPECT_TRUE(hp && bt_ctrl && bt_set && pwr_sw && cap && v_ad && ts && gs_w && gs_r);
            if (hp && bt_ctrl && bt_set && pwr_sw && cap && v_ad && ts && gs_w && gs_r) {
                hp->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 1u; bt_set->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                bt_ctrl->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                pwr_sw->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                cap->handler(&ctx); EXPECT_EQ(ctx.r[2], 90u);
                v_ad->handler(&ctx); EXPECT_EQ(ctx.r[2], 3290u);
                ts->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x00012345u);
                ctx.r[4] = 0x42u; gs_w->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                gs_r->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x42u);
                ctx.r[4] = 0u; bt_set->handler(&ctx);
            }
        }

        // Wave 2: SysMemForKernel UID hold/refcount, type lookup and name search.
        {
            auto* create_type2 = nids.lookup("SysMemForKernel", 0x034129FBu);
            auto* create_uid2 = nids.lookup("SysMemForKernel", 0x0A34C078u);
            auto* get_type = nids.lookup("SysMemForKernel", 0x9F205D3Eu);   // export
            auto* del_type = nids.lookup("SysMemForKernel", 0x1ECAB5C4u);   // export
            auto* hold_uid = nids.lookup("SysMemForKernel", 0x7DDA0E01u);   // export
            auto* release = nids.lookup("SysMemForKernel", 0xB0CA8A4Eu);    // export
            auto* is_hold = nids.lookup("SysMemForKernel", 0xE13DDC87u);    // export
            auto* find = nids.lookup("SysMemForKernel", 0xE3F9C38Eu);       // export
            auto* total = nids.lookup("SysMemForKernel", 0x45332D44u);      // export
            auto* set_ver = nids.lookup("SysMemForKernel", 0x476F687Au);    // export
            auto* get_ver = nids.lookup("SysMemForKernel", 0x6E4F9F62u);    // export
            auto* reboot = nids.lookup("SysMemForKernel", 0xE73FBC0Bu);     // export
            EXPECT_TRUE(create_type2 && create_uid2 && get_type && del_type && hold_uid && release &&
                        is_hold && find && total && set_ver && get_ver && reboot);
            if (create_type2 && create_uid2 && get_type && del_type && hold_uid && release &&
                is_hold && find && total && set_ver && get_ver && reboot) {
                mem.write_block(0x08920000u, "holdtype", 9);
                ctx.r[4] = 0u; ctx.r[5] = 0u;
                create_type2->handler(&ctx);
                const uint32_t type_id = ctx.r[2];
                mem.write_block(0x08920020u, "holdobj", 8);
                ctx.r[4] = type_id; ctx.r[5] = 0x08920020u;
                create_uid2->handler(&ctx);
                const uint32_t uid = ctx.r[2];
                EXPECT_TRUE(type_id != 0u && uid >= 100u);

                ctx.r[4] = uid;
                get_type->handler(&ctx); EXPECT_EQ(ctx.r[2], type_id);
                ctx.r[4] = 0x08920020u;
                find->handler(&ctx); EXPECT_EQ(ctx.r[2], uid);
                ctx.r[4] = uid;
                is_hold->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                hold_uid->handler(&ctx); EXPECT_EQ(ctx.r[2], 2u);
                is_hold->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                release->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                is_hold->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                release->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x800200D4u); // owner ref

                total->handler(&ctx);
                const uint32_t free_total = ctx.r[2];
                EXPECT_TRUE(free_total > 0u);
                ctx.r[4] = 0x00020000u; set_ver->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                get_ver->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x00020000u);
                ctx.r[4] = 0x00010000u; set_ver->handler(&ctx);
                reboot->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);

                ctx.r[4] = type_id;
                del_type->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                del_type->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x800200D8u);
                get_type->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x800200D8u);
            }
        }

        // Wave 2: InterruptManagerForKernel, DDR, I2C, ME memory and UMD state.
        {
            auto* intr_lvl = nids.lookup("InterruptManagerForKernel", 0xB941600Eu);
            auto* intr_stack = nids.lookup("InterruptManagerForKernel", 0xCD36EB65u);
            auto* intr_tbl = nids.lookup("InterruptManagerForKernel", 0x14D4C61Au);
            auto* intr_um = nids.lookup("InterruptManagerForKernel", 0xA1B88367u);
            auto* intr_log = nids.lookup("InterruptManagerForKernel", 0xAB1FC793u);
            auto* intr_clr = nids.lookup("InterruptManagerForKernel", 0xA4C1C627u);
            auto* intr_occ = nids.lookup("InterruptManagerForKernel", 0xF2F1E983u);
            EXPECT_TRUE(intr_lvl && intr_stack && intr_tbl && intr_um && intr_log && intr_clr && intr_occ);
            if (intr_lvl && intr_stack && intr_tbl && intr_um && intr_log && intr_clr && intr_occ) {
                ctx.r[4] = 3u; intr_lvl->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                intr_stack->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x083FFFC0u);
                ctx.r[4] = 0x08921000u; intr_tbl->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 0u; intr_um->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 1u; intr_log->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                intr_clr->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                intr_occ->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 1u; intr_um->handler(&ctx);
            }

            // sceKernelIsSubInterruptOccured (kernel NID 0x4351DD4E), promoted
            // from the trace-catalog pending block. Emulator policy: validate
            // intrNum (0..67) and subIntrNum (>= 0), otherwise report
            // SCE_ERROR_KERNEL_INVALID_INTERRUPT; interrupts are never
            // simulated, so valid arguments report "not occurred" (0).
            auto* intr_sub_occ = nids.lookup("InterruptManagerForKernel", 0x4351DD4Eu);
            EXPECT_TRUE(intr_sub_occ);
            if (intr_sub_occ) {
                ctx.r[4] = 0u; ctx.r[5] = 0u; intr_sub_occ->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 67u; ctx.r[5] = 31u; intr_sub_occ->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 68u; ctx.r[5] = 0u; intr_sub_occ->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x80020065u);
                ctx.r[4] = 0xFFFFFFFFu; ctx.r[5] = 0u; intr_sub_occ->handler(&ctx); // intrNum = -1
                EXPECT_EQ(ctx.r[2], 0x80020065u);
                ctx.r[4] = 3u; ctx.r[5] = 0xFFFFFFFFu; intr_sub_occ->handler(&ctx); // subIntrNum = -1
                EXPECT_EQ(ctx.r[2], 0x80020065u);
            }

            auto* ddr_g = nids.lookup("sceDdr_driver", 0x00E36648u);
            auto* ddr_s = nids.lookup("sceDdr_driver", 0xE0A39D3Eu);
            auto* ddr_p = nids.lookup("sceDdr_driver", 0xCF07B9E2u);
            EXPECT_TRUE(ddr_g && ddr_s && ddr_p);
            if (ddr_g && ddr_s && ddr_p) {
                ctx.r[4] = 7u; ddr_s->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ddr_g->handler(&ctx); EXPECT_EQ(ctx.r[2], 7u);
                ctx.r[4] = 2u; ddr_p->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            }

            auto* i2c_clk = nids.lookup("sceI2c_driver", 0x62C7E1E4u);
            auto* i2c_tx = nids.lookup("sceI2c_driver", 0x8CBD8CCFu);
            auto* i2c_rx = nids.lookup("sceI2c_driver", 0x47BDEAAAu);
            auto* i2c_rst = nids.lookup("sceI2c_driver", 0xD35FC17Du);
            auto* i2c_poll = nids.lookup("sceI2c_driver", 0x4020DC7Eu);
            EXPECT_TRUE(i2c_clk && i2c_tx && i2c_rx && i2c_rst && i2c_poll);
            if (i2c_clk && i2c_tx && i2c_rx && i2c_rst && i2c_poll) {
                ctx.r[4] = 100u; i2c_clk->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 0x31u; ctx.r[5] = 4u; i2c_tx->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 0x31u; ctx.r[5] = 2u; i2c_rx->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 1u; i2c_poll->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                i2c_rst->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            }

            auto* me_malloc = nids.lookup("sceMeMemory_driver", 0x92D3BAA1u);
            auto* me_calloc = nids.lookup("sceMeMemory_driver", 0xC4EDA9F4u);
            auto* me_free = nids.lookup("sceMeMemory_driver", 0x6ED69327u);
            auto* me_boot = nids.lookup("sceMeCore_driver", 0x5DFF5C50u);
            EXPECT_TRUE(me_malloc && me_calloc && me_free && me_boot);
            if (me_malloc && me_calloc && me_free && me_boot) {
                ctx.r[4] = 0x100u; me_malloc->handler(&ctx);
                const uint32_t a1 = ctx.r[2];
                EXPECT_TRUE(a1 != 0u);
                ctx.r[4] = 2u; ctx.r[5] = 0x20u; me_calloc->handler(&ctx);
                const uint32_t a2 = ctx.r[2];
                EXPECT_TRUE(a2 != 0u && a2 != a1);
                EXPECT_EQ(mem.read_u32(a2), 0u);
                me_free->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                me_boot->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            }

            auto* umd_clr = nids.lookup("sceUmd", 0x6EDF57F1u);
            auto* umd_cb = nids.lookup("sceUmd", 0xA55109DDu);
            EXPECT_TRUE(umd_clr && umd_cb);
            if (umd_clr && umd_cb) {
                umd_clr->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                umd_cb->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u); // no program has registered one
            }
        }

        // Wave 3: SysMemForKernel block query/resize/separate/joint, heap info,
        // ID list, DNAS, plus IoFileMgrForKernel VFS fd checks and UMD callbacks.
        {
            auto* alloc3 = nids.lookup("SysMemForKernel", 0x7158CE7Eu);
            auto* qinfo = nids.lookup("SysMemForKernel", 0xE860BE8Fu);   // sceKernelQueryMemoryBlockInfo
            auto* qpart = nids.lookup("SysMemForKernel", 0xC4EEAF20u);   // sceKernelQueryMemoryPartitionInfo
            auto* resize = nids.lookup("SysMemForKernel", 0xFB5BEB66u);  // sceKernelResizeMemoryBlock
            auto* sep = nids.lookup("SysMemForKernel", 0xF7E78B33u);     // sceKernelSeparateMemoryBlock
            auto* joint = nids.lookup("SysMemForKernel", 0x1AB50974u);   // sceKernelJointMemoryBlock
            auto* sysinfo = nids.lookup("SysMemForKernel", 0x57FA5AF4u); // export
            auto* setdnas = nids.lookup("SysMemForKernel", 0x982A4779u); // export
            auto* getdnas = nids.lookup("SysMemForKernel", 0xBFD53FB7u); // export
            EXPECT_TRUE(alloc3 && qinfo && qpart && resize && sep && joint && sysinfo && setdnas && getdnas);
            if (alloc3 && qinfo && qpart && resize && sep && joint && sysinfo && setdnas && getdnas) {
                ctx.r[4] = 1u; ctx.r[5] = 0u; ctx.r[6] = 0u; ctx.r[7] = 0x400u;
                alloc3->handler(&ctx);
                const uint32_t blk = ctx.r[2];
                EXPECT_TRUE(blk >= 0x1000u);

                // The structures and arguments that uOFW documents (sysmem/memory.c).
                const auto address_and_size = [&](uint32_t id, uint32_t size) {
                    mem.write_u32(0x08922200u, 56u);
                    ctx.r[4] = id; ctx.r[5] = 0x08922200u; qinfo->handler(&ctx);
                    EXPECT_EQ(ctx.r[2], 0u);
                    EXPECT_EQ(mem.read_u32(0x0892222Cu), size);
                    EXPECT_EQ(mem.read_u32(0x08922234u), 1u);
                    return mem.read_u32(0x08922228u);
                };
                mem.write_u32(0x08922200u, 16u);
                ctx.r[4] = blk; ctx.r[5] = 0x08922200u; qinfo->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x80020001u);
                const uint32_t base_addr = address_and_size(blk, 0x400u);
                EXPECT_TRUE(base_addr != 0u);

                ctx.r[4] = blk; ctx.r[5] = 0u; ctx.r[6] = 0x400u; resize->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(address_and_size(blk, 0x800u), base_addr);
                ctx.r[4] = blk; ctx.r[5] = static_cast<uint32_t>(-0x100); ctx.r[6] = static_cast<uint32_t>(-0x1FF);
                resize->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(address_and_size(blk, 0x600u), base_addr + 0x100u);
                ctx.r[4] = blk; ctx.r[5] = 0x100u; ctx.r[6] = 0x100u; resize->handler(&ctx);
                EXPECT_EQ(address_and_size(blk, 0x800u), base_addr);
                ctx.r[4] = blk; ctx.r[5] = 0u; ctx.r[6] = 0x01000000u; resize->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200DBu);

                ctx.r[4] = blk; ctx.r[5] = 0u; ctx.r[6] = 0x2FFu; sep->handler(&ctx);
                const uint32_t tail = ctx.r[2];
                EXPECT_TRUE(tail != 0u && tail != blk);
                EXPECT_EQ(address_and_size(blk, 0x300u), base_addr);
                EXPECT_EQ(address_and_size(tail, 0x500u), base_addr + 0x300u);
                ctx.r[4] = blk; ctx.r[5] = 0u; ctx.r[6] = 0x300u; sep->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200E3u);
                ctx.r[4] = tail; ctx.r[5] = 1u; ctx.r[6] = 0x100u; sep->handler(&ctx); // keeps the end
                const uint32_t middle = ctx.r[2];
                EXPECT_EQ(address_and_size(tail, 0x100u), base_addr + 0x700u);
                EXPECT_EQ(address_and_size(middle, 0x400u), base_addr + 0x300u);

                ctx.r[4] = blk; ctx.r[5] = tail; joint->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200E1u);
                ctx.r[4] = blk; ctx.r[5] = middle; joint->handler(&ctx);
                const uint32_t joined = ctx.r[2];
                EXPECT_TRUE(joined < 0x80000000u && joined != blk && joined != middle);
                EXPECT_EQ(address_and_size(joined, 0x700u), base_addr);
                mem.write_u32(0x08922200u, 56u);
                ctx.r[4] = blk; ctx.r[5] = 0x08922200u; qinfo->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200CBu); // its id is gone
                auto* block_size = nids.lookup("SysMemForKernel", 0xCC31DEADu);
                auto* lock = nids.lookup("SysMemForKernel", 0xEE867074u); // sceKernelSizeLockMemoryBlock
                ctx.r[4] = joined; block_size->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x700u);
                ctx.r[4] = blk; block_size->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = joined; lock->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = joined; ctx.r[5] = 0u; ctx.r[6] = 0x100u;
                resize->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x800200DAu);
                sep->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x800200DAu);
                ctx.r[5] = tail; joint->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x800200DAu);

                mem.write_u32(0x08922300u, 16u);
                ctx.r[4] = 1u; ctx.r[5] = 0x08922300u; qpart->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(mem.read_u32(0x08922304u), 0x08000000u); // kernel partition
                EXPECT_EQ(mem.read_u32(0x08922308u), 0x00300000u);
                EXPECT_EQ(mem.read_u32(0x0892230Cu), 0xCu);
                ctx.r[4] = 9u; qpart->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x80020001u);

                // Goes through the whole partition piece by piece (uOFW, sysmem/sysmem.c).
                constexpr uint32_t info_at = 0x08922320u;
                const auto next_piece = [&](uint32_t start) {
                    ctx.r[4] = 1u; ctx.r[5] = start; ctx.r[6] = info_at; sysinfo->handler(&ctx);
                    return std::pair{mem.read_u32(info_at), mem.read_u32(info_at + 4u)};
                };
                const auto [pieces, partition_size] = next_piece(1u);
                EXPECT_TRUE(pieces >= 2u);
                EXPECT_EQ(partition_size, 0x00300000u);
                uint32_t expected_address = 0x08000000u, used = 0u, unused = 0u;
                for (uint32_t i = 0; i < pieces; ++i) {
                    const auto [address, size] = next_piece(0u);
                    EXPECT_EQ(address, expected_address);
                    expected_address += size & ~3u;
                    ((size & 1u) != 0u ? unused : used)++;
                }
                EXPECT_EQ(expected_address, 0x08300000u);
                EXPECT_TRUE(used >= 1u && unused >= 1u);
                EXPECT_TRUE(next_piece(0u) == std::pair(0x08000000u, 1u));
                ctx.r[4] = 0x1234u; setdnas->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                getdnas->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x1234u);
                ctx.r[4] = 0u; setdnas->handler(&ctx);
            }

            auto* io_hook = nids.lookup("IoFileMgrForKernel", 0x22F15793u);
            auto* io_valid = nids.lookup("IoFileMgrForKernel", 0x2B6A9B21u);
            auto* io_term = nids.lookup("IoFileMgrForKernel", 0x76DA16E3u);
            EXPECT_TRUE(io_hook && io_valid && io_term);
            if (io_hook && io_valid && io_term) {
                ctx.r[4] = 0x08923000u; io_hook->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 1u; io_valid->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 0xFFFFu; io_valid->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x80020323u);
                ctx.r[4] = 0xFFFFu; io_term->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x80020323u);
                ctx.r[4] = 1u; io_term->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            }

            auto* umd_cb_set = nids.lookup("sceUmd", 0x060E934Du);
            auto* umd_cb_get = nids.lookup("sceUmd", 0xA55109DDu);
            auto* umd_event = nids.lookup("sceUmd", 0xD2214D75u);
            EXPECT_TRUE(umd_cb_set && umd_cb_get && umd_event);
            if (umd_cb_set && umd_cb_get && umd_event) {
                ctx.r[4] = 0x180u; umd_cb_set->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                umd_cb_get->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x180u);
                umd_event->handler(&ctx); EXPECT_TRUE(ctx.r[2] != 0u && ctx.r[2] < 0x80000000u);
                ctx.r[4] = 0u; umd_cb_set->handler(&ctx);
            }
        }

        // Wave 4: GameInfo / QTGP / get-ID callback / memory helpers, UID control
        // blocks, ME wrapper + power/GE aliases, IO UID and UMD replace state.
        {
            auto* get_info = nids.lookup("SysMemForKernel", 0xEF29061Cu);   // import
            auto* copy_info = nids.lookup("SysMemForKernel", 0xB9B7281Au);  // export
            auto* set_qtgp2 = nids.lookup("SysMemForKernel", 0x9E5B1ACBu);  // import
            auto* get_qtgp2 = nids.lookup("SysMemForKernel", 0x474CA24Fu);  // import
            auto* set_qtgp3 = nids.lookup("SysMemForKernel", 0xFC639A2Bu);  // export
            auto* get_qtgp3 = nids.lookup("SysMemForKernel", 0x43E0A861u);  // export
            auto* sdk_ver = nids.lookup("SysMemForKernel", 0xB4F00CB5u);    // import
            auto* allow_get = nids.lookup("SysMemForKernel", 0x4972F9D1u);
            auto* dnas_set = nids.lookup("SysMemForKernel", 0x982A4779u);
            EXPECT_TRUE(get_info && copy_info && set_qtgp2 && get_qtgp2 && set_qtgp3 &&
                        get_qtgp3 && sdk_ver && allow_get && dnas_set);
            if (get_info && copy_info && set_qtgp2 && get_qtgp2 && set_qtgp3 &&
                get_qtgp3 && sdk_ver && allow_get && dnas_set) {
                get_info->handler(&ctx);
                const uint32_t info_addr = ctx.r[2];
                EXPECT_TRUE(info_addr >= 0x08000000u && info_addr < 0x08300000u); // the kernel's memory
                EXPECT_EQ(mem.read_u32(info_addr + 0u), 220u);
                EXPECT_EQ(mem.read_u32(info_addr + 64u), 0u);
                EXPECT_EQ(mem.read_cstr(info_addr + 68u, 16), std::string("ULUS00001"));
                EXPECT_EQ(mem.read_cstr(info_addr + 88u, 8), std::string("6.60"));
                EXPECT_EQ(mem.read_u32(info_addr + 100u), 0x06060110u);
                EXPECT_EQ(mem.read_u32(info_addr + 104u), 0x00010000u);
                EXPECT_EQ(mem.read_u32(info_addr + 108u), 0u);
                EXPECT_EQ(mem.read_u32(info_addr + 212u), 1u);

                sdk_ver->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x06060110u);

                mem.write_block(0x08924000u, "QTGP2ABC", 8);
                ctx.r[4] = 0x08924000u; set_qtgp2->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 0x08924020u; get_qtgp2->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(mem.read_cstr(0x08924020u, 8), std::string("QTGP2ABC"));
                EXPECT_EQ(mem.read_cstr(info_addr + 40u, 8), std::string("QTGP2ABC"));

                mem.write_block(0x08924100u, "0123456789ABCDEF", 16);
                ctx.r[4] = 0x08924100u; set_qtgp3->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 0x08924120u; get_qtgp3->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(mem.read_cstr(0x08924120u, 16), std::string("0123456789ABCDEF"));
                EXPECT_EQ(mem.read_cstr(info_addr + 48u, 16), std::string("0123456789ABCDEF"));

                ctx.r[4] = 0x55u; dnas_set->handler(&ctx);
                EXPECT_EQ(mem.read_u32(info_addr + 108u), 0x55u);
                ctx.r[4] = 0u; dnas_set->handler(&ctx);

                // CopyGameInfo honors the caller-supplied size field.
                mem.write_u32(0x08924200u, 220u);
                ctx.r[4] = 0x08924200u; copy_info->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(mem.read_u32(0x08924200u), 220u);
                EXPECT_EQ(mem.read_cstr(0x08924244u, 16), std::string("ULUS00001"));
                EXPECT_EQ(mem.read_u32(0x08924200u + 64u), 0u);
                ctx.r[4] = 0u; copy_info->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200D9u);
            }

            auto* alloc4 = nids.lookup("SysMemForKernel", 0x7158CE7Eu);
            auto* head_addr = nids.lookup("SysMemForKernel", 0xF12A62F7u); // export
            auto* part_free = nids.lookup("SysMemForKernel", 0x13F4A0DEu); // export
            auto* memset_fn = nids.lookup("SysMemForKernel", 0x8AE776AFu); // export
            auto* max_free4 = nids.lookup("SysMemForKernel", 0xA291F107u);
            EXPECT_TRUE(alloc4 && head_addr && part_free && memset_fn && max_free4);
            if (alloc4 && head_addr && part_free && memset_fn && max_free4) {
                ctx.r[4] = 1u; ctx.r[5] = 0u; ctx.r[6] = 0u; ctx.r[7] = 0x200u;
                alloc4->handler(&ctx);
                const uint32_t blk = ctx.r[2];
                ctx.r[4] = blk; head_addr->handler(&ctx);
                const uint32_t blk_addr = ctx.r[2];
                EXPECT_TRUE(blk_addr >= 0x08000000u && blk_addr < 0x08300000u);
                ctx.r[4] = 0x7777u; head_addr->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);

                max_free4->handler(&ctx);
                const uint32_t free_a = ctx.r[2];
                ctx.r[4] = 2u;
                part_free->handler(&ctx);
                EXPECT_EQ(ctx.r[2], free_a);

                for (uint32_t i = 0; i < 16; ++i) mem.write_u8(0x08925000u + i, 0xAAu);
                ctx.r[4] = 0x08925000u; ctx.r[5] = 0x1FFu; ctx.r[6] = 16u;
                memset_fn->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x08925000u);
                for (uint32_t i = 0; i < 16; ++i) {
                    EXPECT_EQ(mem.read_u8(0x08925000u + i), 0xFFu);
                }
            }

            // sceKernelGetId invokes the registered guest callback once and consumes it.
            auto* register_get_id = nids.lookup("SysMemForKernel", 0x310802A9u);
            auto* get_id = nids.lookup("SysMemForKernel", 0xD0C1460Du);
            EXPECT_TRUE(register_get_id && get_id);
            if (register_get_id && get_id) {
                anypsp::DispatchTable dt;
                dt.register_function(0x08930000u, [](anypsp::CpuContext* c) {
                    const std::string path = c->mem->read_cstr(c->r[4], 64);
                    EXPECT_EQ(path, std::string("ms0:/PSP/GAME/test"));
                    const std::string id = "ULUS00001|0x1234";
                    c->mem->write_block(c->r[5], id.c_str(), static_cast<uint32_t>(id.size() + 1));
                    c->r[2] = 0;
                });
                mem.write_block(0x08926000u, "ms0:/PSP/GAME/test", 19);
                ctx.r[4] = 0x08930000u;
                register_get_id->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                ctx.dispatch_table = &dt;
                ctx.r[4] = 0x08926000u;
                ctx.r[5] = 0x08926100u;
                get_id->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(mem.read_cstr(0x08926100u, 32), std::string("ULUS00001|0x1234"));
                ctx.r[4] = 0x08926000u;
                ctx.r[5] = 0x08926100u;
                get_id->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200D8u); // callback was unregistered
                ctx.dispatch_table = nullptr;
            }

            // Synthetic UID control block views.
            auto* create_type4 = nids.lookup("SysMemForKernel", 0x034129FBu);
            auto* create_uid4 = nids.lookup("SysMemForKernel", 0x0A34C078u);
            auto* del_uid4 = nids.lookup("SysMemForKernel", 0x361F0F88u);
            auto* del_type4 = nids.lookup("SysMemForKernel", 0x1ECAB5C4u);
            auto* get_cb = nids.lookup("SysMemForKernel", 0xC90B0992u);
            auto* get_cb_type = nids.lookup("SysMemForKernel", 0x44BDF332u);
            EXPECT_TRUE(create_type4 && create_uid4 && del_uid4 && del_type4 && get_cb && get_cb_type);
            if (create_type4 && create_uid4 && del_uid4 && del_type4 && get_cb && get_cb_type) {
                mem.write_block(0x08926200u, "cbtype", 7);
                ctx.r[4] = 0x08926200u; ctx.r[5] = 0u; ctx.r[6] = 0u; ctx.r[7] = 0u;
                create_type4->handler(&ctx);
                const uint32_t type_id = ctx.r[2];
                mem.write_block(0x08926220u, "cbobject", 9);
                ctx.r[4] = type_id; ctx.r[5] = 0x08926220u;
                create_uid4->handler(&ctx);
                const uint32_t uid = ctx.r[2];

                ctx.r[4] = uid; ctx.r[5] = 0x08926300u;
                get_cb->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                const uint32_t cb = mem.read_u32(0x08926300u);
                EXPECT_TRUE(cb != 0u);
                EXPECT_EQ(mem.read_u32(cb + 12u), uid);
                EXPECT_EQ(mem.read_u32(cb + 8u) != 0u, true); // meta -> type CB
                EXPECT_EQ(mem.read_u8(cb + 21u), 9u);
                const uint32_t meta = mem.read_u32(cb + 8u);
                EXPECT_EQ(mem.read_cstr(mem.read_u32(cb + 16u), 32), std::string("cbobject"));
                EXPECT_EQ(mem.read_u32(meta + 12u), type_id);
                EXPECT_EQ(mem.read_cstr(mem.read_u32(meta + 16u), 32), std::string("cbtype"));

                ctx.r[4] = uid; ctx.r[5] = meta; ctx.r[6] = 0x08926310u;
                get_cb_type->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(mem.read_u32(0x08926310u), cb);

                mem.write_u32(0x08926320u + 12u, 0x7777u);
                ctx.r[4] = uid; ctx.r[5] = 0x08926320u; ctx.r[6] = 0x08926310u;
                get_cb_type->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200D8u);

                ctx.r[4] = 0x9999u; ctx.r[5] = 0x08926300u;
                get_cb->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x800200D8u);

                ctx.r[4] = uid; del_uid4->handler(&ctx);
                ctx.r[4] = type_id; del_type4->handler(&ctx);
            }

            auto* reg_mon = nids.lookup("InterruptManagerForKernel", 0xDBD52A5Du);
            auto* rel_mon = nids.lookup("InterruptManagerForKernel", 0x19596CD3u);
            EXPECT_TRUE(reg_mon && rel_mon);
            if (reg_mon && rel_mon) {
                ctx.r[4] = 0x08926400u; ctx.r[5] = 0x08926410u;
                reg_mon->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                rel_mon->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            }

            auto* me_init = nids.lookup("sceMeWrapper_driver", 0x24317CD0u);
            auto* me_end = nids.lookup("sceMeWrapper_driver", 0x5F6BF6DFu);
            auto* me_malloc_w = nids.lookup("sceMeWrapper_driver", 0x92D3BAA1u);
            auto* me_calloc_w = nids.lookup("sceMeWrapper_driver", 0xC4EDA9F4u);
            auto* me_free_w = nids.lookup("sceMeWrapper_driver", 0x6ED69327u);
            auto* me_clk = nids.lookup("sceMePower_driver", 0x0DEFA6A5u);
            auto* me_avc = nids.lookup("sceMeWrapper_driver", 0xB37562AAu);
            auto* avc_get = nids.lookup("sceSyscon_driver", 0x3932315Du);
            auto* pwr_wait = nids.lookup("scePower_driver", 0x3300D85Au);
            auto* ge_addr = nids.lookup("sceGe_driver", 0x7D662DF2u);
            EXPECT_TRUE(me_init && me_end && me_malloc_w && me_calloc_w && me_free_w &&
                        me_clk && me_avc && avc_get && pwr_wait && ge_addr);
            if (me_init && me_end && me_malloc_w && me_calloc_w && me_free_w &&
                me_clk && me_avc && avc_get && pwr_wait && ge_addr) {
                me_init->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 0x80u; me_malloc_w->handler(&ctx);
                const uint32_t wa = ctx.r[2];
                EXPECT_TRUE(wa != 0u);
                ctx.r[4] = 2u; ctx.r[5] = 0x10u; me_calloc_w->handler(&ctx);
                const uint32_t wb = ctx.r[2];
                EXPECT_TRUE(wb != 0u && wb != wa);
                EXPECT_EQ(mem.read_u32(wb), 0u);
                me_free_w->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                me_end->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 3u; me_clk->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 1u; me_avc->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                avc_get->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                ctx.r[4] = 0u; me_avc->handler(&ctx);
                avc_get->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                pwr_wait->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ge_addr->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x04000000u);
            }

            auto* io_uid = nids.lookup("IoFileMgrForKernel", 0xDCCD6185u);
            EXPECT_TRUE(io_uid);
            if (io_uid) {
                ctx.r[4] = 1u; io_uid->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                ctx.r[4] = 0xFFFFu; io_uid->handler(&ctx); EXPECT_EQ(ctx.r[2], 0x80020323u);
            }

            auto* umd_medium = nids.lookup("sceUmd", 0xA9B5B972u);
            auto* umd_info = nids.lookup("sceUmd", 0xBA3D2A5Fu);
            auto* umd_permit = nids.lookup("sceUmd", 0x0B14CE61u);
            auto* umd_prohibit = nids.lookup("sceUmd", 0x4F017CDEu);
            auto* get_allow = nids.lookup("SysMemForKernel", 0x4972F9D1u);
            EXPECT_TRUE(umd_medium && umd_info && umd_permit && umd_prohibit && get_allow);
            if (umd_medium && umd_info && umd_permit && umd_prohibit && get_allow) {
                umd_medium->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                mem.write_u32(0x08926500u, 8u);
                mem.write_u32(0x08926504u, 0u);
                ctx.r[4] = 0x08926500u; umd_info->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                EXPECT_EQ(mem.read_u32(0x08926504u), 0x10u);
                ctx.r[4] = 0u; umd_info->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0x80010016u); // as for programs
                umd_prohibit->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                get_allow->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                umd_permit->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                get_allow->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                umd_prohibit->handler(&ctx);
                get_allow->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
            }
        }

        // Wave 5: named pending trace-catalog NIDs promoted to real handlers.
        // ModuleMgrForKernel LoadModule family, the
        // SysMemForKernel user-library work area, and the LoadCoreForKernel
        // unlink alias (uofw: sceKernelUnlinkLibraryEntries always returns OK).
        {
            auto* load_for_kernel = nids.lookup("ModuleMgrForKernel", 0x939E4270u);
            auto* load_buffer_for_kernel = nids.lookup("ModuleMgrForKernel", 0x4E62C48Au);
            auto* load_ms6 = nids.lookup("ModuleMgrForKernel", 0xE8422026u);
            EXPECT_TRUE(load_for_kernel && load_buffer_for_kernel && load_ms6);
            if (load_for_kernel && load_buffer_for_kernel && load_ms6) {
                EXPECT_EQ(load_for_kernel->name, "sceKernelLoadModuleForKernel");
                EXPECT_EQ(load_buffer_for_kernel->name, "sceKernelLoadModuleBufferForKernel");
                EXPECT_EQ(load_ms6->name, "sceKernelLoadModuleForLoadExecVSHMs6");
                EXPECT_TRUE(load_for_kernel->implemented &&
                            load_buffer_for_kernel->implemented &&
                            load_ms6->implemented);
                ctx.r[4] = 0x08927000u; ctx.r[5] = 0u; ctx.r[6] = 0u;
                load_for_kernel->handler(&ctx);
                EXPECT_TRUE(ctx.r[2] >= 0x80000000u); // there is no such file
                load_buffer_for_kernel->handler(&ctx);
                EXPECT_TRUE(ctx.r[2] >= 0x80000000u); // nor a module in the buffer
                ctx.r[4] = 0u; ctx.r[5] = 0x08927000u;
                load_ms6->handler(&ctx);
                EXPECT_TRUE(ctx.r[2] >= 0x80000000u);
            }

            // sceKernelGetUsersystemLibWork hands back a pointer to a dedicated
            // place in the kernel's memory, which holds what the Set function got.
            auto* usersys_work = nids.lookup("SysMemForKernel", 0xFE3CF2BCu);
            EXPECT_TRUE(usersys_work);
            if (usersys_work) {
                EXPECT_EQ(usersys_work->name, "sceKernelGetUsersystemLibWork");
                EXPECT_TRUE(usersys_work->implemented);
                usersys_work->handler(&ctx);
                const uint32_t work = ctx.r[2];
                EXPECT_TRUE(work >= 0x08000000u && work < 0x08300000u);
                auto* set_work = nids.lookup("SysMemUserForUser", anypsp::nid::compute_nid("sceKernelSetUsersystemLibWork"));
                ctx.r[4] = 0x08900100u; ctx.r[5] = 0x08900200u; ctx.r[6] = 0x08900300u;
                set_work->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
                const uint32_t expected[] = {16u, 0x08900100u, 0x08900200u, 0x08900300u};
                for (uint32_t i = 0; i < 4; ++i) EXPECT_EQ(mem.read_u32(work + i * 4u), expected[i]);
            }

            // sceKernelUnlinkLibraryEntries was promoted from the pending block
            // to an alias of the LoadCore unlink handler; uofw always returns OK.
            auto* lc_unlink = nids.lookup("LoadCoreForKernel", 0x0295CFCEu);
            EXPECT_TRUE(lc_unlink && lc_unlink->implemented);
            EXPECT_EQ(lc_unlink ? lc_unlink->name : "", "sceKernelUnlinkLibraryEntries");
            if (lc_unlink && lc_unlink->implemented) {
                ctx.r[4] = 0x08927100u; ctx.r[5] = 0u;
                lc_unlink->handler(&ctx);
                EXPECT_EQ(ctx.r[2], 0u);
            }
        }

        // Regression: scePower driver NIDs whose in-tree registrations live
        // under driver NIDs (sceCoreExtras) rather than SHA-1 NIDs must wire
        // to the real handlers. Previously lookup_user_handler only did SHA-1
        // lookups, so these four silently fell back to the pending stub
        // (0x8002013C) despite implemented=true.
        {
            struct {
                uint32_t drv_nid;
                uint32_t user_nid;
            } power_cases[] = {
                {0x545A7F3Cu, 0x545A7F3Cu}, // scePowerSetClockFrequency300
                {0xA4E93389u, 0xA4E93389u}, // scePowerSetClockFrequency280
                {0xEBD177D6u, 0xEBD177D6u}, // scePowerSetClockFrequency350
                // scePowerCheckWlanCoexistenceClock, whose NIDs differ (uOFW power.c)
                {0x693F6CF0u, 0xA85880D0u},
            };
            for (const auto& c : power_cases) {
                auto* drv = nids.lookup("scePower_driver", c.drv_nid);
                auto* usr = nids.lookup("scePower", c.user_nid);
                EXPECT_TRUE(drv && usr);
                if (drv && usr) {
                    EXPECT_TRUE(drv->implemented);
                    EXPECT_EQ(drv->handler, usr->handler);
                    ctx.r[2] = 0xDEADBEEFu;
                    ctx.r[4] = 222u; ctx.r[5] = 222u; ctx.r[6] = 111u;
                    drv->handler(&ctx);
                    // Wi-Fi does not slow down a PSP-2000 (uOFW: 1).
                    EXPECT_EQ(ctx.r[2], c.user_nid == 0xA85880D0u ? 1u : 0u);
                }
            }
        }

        // LoadCoreForKernel lock/unlock and load-core CB query: uofw models
        // these on the CPU interrupt state and the static g_loadCore control
        // block; AnyPSP uses a load-core-local interrupt flag and a zeroed
        // block of the kernel's memory.
        {
            auto* lc_lock = nids.lookup("LoadCoreForKernel", 0x1999032Fu);
            auto* lc_unlock = nids.lookup("LoadCoreForKernel", 0xB6C037EAu);
            auto* lc_cb = nids.lookup("LoadCoreForKernel", 0x696594C8u);
            auto* lc_lock_canon = nids.lookup("LoadCoreForKernel", 0x4440853Bu);
            auto* lc_unlock_canon = nids.lookup("LoadCoreForKernel", 0xFA3101A4u);
            auto* lc_cb_canon = nids.lookup("LoadCoreForKernel", 0xC99DD47Au);
            EXPECT_TRUE(lc_lock && lc_unlock && lc_cb &&
                        lc_lock_canon && lc_unlock_canon && lc_cb_canon);
            if (lc_lock && lc_unlock && lc_cb &&
                lc_lock_canon && lc_unlock_canon && lc_cb_canon) {
                EXPECT_EQ(lc_lock->handler, lc_lock_canon->handler);
                EXPECT_EQ(lc_unlock->handler, lc_unlock_canon->handler);
                EXPECT_EQ(lc_cb->handler, lc_cb_canon->handler);
                // Deterministic regardless of prior state: force enabled.
                ctx.r[4] = 1u; lc_unlock->handler(&ctx);
                ctx.r[2] = 0xFFFFFFFFu;
                lc_lock->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                ctx.r[2] = 0xFFFFFFFFu;
                lc_lock->handler(&ctx); EXPECT_EQ(ctx.r[2], 0u);
                ctx.r[4] = 1u; lc_unlock->handler(&ctx);
                ctx.r[2] = 0xFFFFFFFFu;
                lc_lock->handler(&ctx); EXPECT_EQ(ctx.r[2], 1u);
                ctx.r[4] = 1u; lc_unlock->handler(&ctx); // leave enabled
                // QueryLoadCoreCB: dedicated zeroed synthetic region.
                lc_cb->handler(&ctx);
                const uint32_t load_core = ctx.r[2];
                EXPECT_TRUE(load_core >= 0x08000000u && load_core < 0x08300000u);
                for (uint32_t off = 0; off < 16; off += 4) {
                    EXPECT_EQ(mem.read_u32(load_core + off), 0u);
                }
            }
        }

        // SysMemForKernel sceKernelMemmoveWithFill: uofw copies size bytes
        // src->dst (memmove semantics) then scrubs the source with fill, with
        // five documented short-circuits (see sce_kernel_wave_c.cpp).
        {
            auto* mmf = nids.lookup("SysMemForKernel", 0x0D1D8AC8u);
            auto* mmf_trace = nids.lookup("SysMemForKernel", 0x9B20ACEFu);
            EXPECT_TRUE(mmf && mmf_trace);
            if (mmf && mmf_trace && mmf->implemented) {
                // The trace NID is the true export NID (sysmem_exports.exp).
                EXPECT_EQ(mmf->handler, mmf_trace->handler);
                const uint32_t size = 256u;
                std::vector<uint8_t> pattern(size);
                for (uint32_t i = 0; i < size; ++i)
                    pattern[i] = static_cast<uint8_t>(i * 7u + 1u);
                std::vector<uint8_t> got(size);
                // Aligned copy+scrub: src/dst 64B-aligned, dist 0x1000.
                const uint32_t src_a = 0x08800000u;
                const uint32_t dst_a = src_a + 0x1000u;
                mem.write_block(src_a, pattern.data(), size);
                mem.write_block(dst_a, pattern.data(), size); // sentinel
                ctx.r[4] = dst_a; ctx.r[5] = src_a; ctx.r[6] = size;
                ctx.r[7] = 0xA5A5BEEFu;
                ctx.r[2] = 0u;
                mmf->handler(&ctx);
                EXPECT_EQ(ctx.r[2], dst_a);
                mem.read_block(dst_a, got.data(), size);
                EXPECT_EQ(got, pattern); // dst received the source bytes
                const std::vector<uint8_t> expect_scrub(size, 0xEFu);
                mem.read_block(src_a, got.data(), size);
                EXPECT_EQ(got, expect_scrub); // source scrubbed with r[7] & 0xFF
                // Short-circuit 1: realDst == realSrc -> full no-op.
                const uint32_t s1 = 0x08802000u;
                mem.write_block(s1, pattern.data(), size);
                ctx.r[4] = s1; ctx.r[5] = s1; ctx.r[6] = size;
                ctx.r[7] = 0x00u;
                mmf->handler(&ctx);
                EXPECT_EQ(ctx.r[2], s1);
                mem.read_block(s1, got.data(), size);
                EXPECT_EQ(got, pattern); // untouched: no copy, no scrub
                // Short-circuit 4: dist = 40 < 63 -> copy only, no scrub.
                const uint32_t s4 = 0x08803000u;
                mem.write_block(s4, pattern.data(), 32u);
                ctx.r[4] = s4 + 40u; ctx.r[5] = s4; ctx.r[6] = 32u;
                ctx.r[7] = 0xEFu;
                mmf->handler(&ctx);
                EXPECT_EQ(ctx.r[2], s4 + 40u);
                const std::vector<uint8_t> head32(pattern.begin(), pattern.begin() + 32);
                std::vector<uint8_t> got32(32u);
                mem.read_block(s4, got32.data(), 32u);
                EXPECT_EQ(got32, head32); // source untouched: no scrub
                mem.read_block(s4 + 40u, got32.data(), 32u);
                EXPECT_EQ(got32, head32); // dst received the copy
                // Overlap on the aligned path (dst = src + 64, size 256):
                // documented normalisation — the non-overlapping dst tail
                // holds the shifted copy, the source region is fully scrubbed
                // (uofw's interleaved loops would differ mid-source).
                const uint32_t s5 = 0x08804000u;
                mem.write_block(s5, pattern.data(), size);
                ctx.r[4] = s5 + 64u; ctx.r[5] = s5; ctx.r[6] = size;
                ctx.r[7] = 0xEFu;
                mmf->handler(&ctx);
                std::vector<uint8_t> tail(64u);
                mem.read_block(s5 + 256u, tail.data(), 64u);
                std::vector<uint8_t> expect_tail(pattern.begin() + 192, pattern.end());
                EXPECT_EQ(tail, expect_tail); // [src+256, dst+size) = shifted copy
                std::vector<uint8_t> got64(64u);
                mem.read_block(s5, got64.data(), 64u);
                EXPECT_EQ(got64, std::vector<uint8_t>(64u, 0xEFu)); // source fully scrubbed
            }
        }

        // 2026-12-27 PSPSDK export audit (git history,
        // "Eighth milestone"): three catalog entries whose NID<->name binding
        // is SHA-1-verified are wired to their existing safe-stub handlers.
        // scePower_driver 0x2B51FE2F/0x2875994B are the SHA-1 NIDs of
        // scePowerGetWlanActivity/scePowerRequestSuspendTouchAndGo (PSPSDK
        // imports them from scePower named and from scePower_driver under
        // placeholder names with the same NIDs); scePaf 0x503BA324 is the
        // SHA-1 NID of sce_paf_private_fread. 2026-12-27 name<->NID
        // cross-reference audit ("Ninth milestone"): vsh/scePaf.S mislabels
        // 0x07A5F495 as fread; psp_niddb_verified.xml and SHA-1 both give
        // sce_paf_private_fputc = 0x07A5F495. Both are functional since
        // scePafStdio and tested in test_paf_libraries.cpp. Before this wiring the driver entries returned the
        // pending-stub error despite the names being cataloged.
        {
            struct {
                const char* lib;
                uint32_t nid;
                const char* user_lib;
                uint32_t user_nid;
            } pspsdk_cases[] = {
                {"scePower_driver", 0x2B51FE2Fu, "scePower", 0x2B51FE2Fu},
                {"scePower_driver", 0x2875994Bu, "scePower", 0x2875994Bu},
            };
            for (const auto& c : pspsdk_cases) {
                auto* e = nids.lookup(c.lib, c.nid);
                auto* u = nids.lookup(c.user_lib, c.user_nid);
                EXPECT_TRUE(e && u);
                if (e && u) {
                    EXPECT_TRUE(e->implemented);
                    EXPECT_EQ(e->handler, u->handler);
                    ctx.r[2] = 0xDEADBEEFu;
                    e->handler(&ctx);
                    EXPECT_EQ(ctx.r[2], 0u);
                }
            }
            // Ninth-milestone label corrections: the verified NID database and
            // the SHA-1 rule agree that 0x07A5F495 is sce_paf_private_fputc
            // (PSPSDK's scePaf.S mislabels it as fread) and 0x503BA324 is
            // sce_paf_private_fread.
            auto* paf_fputc = nids.lookup("scePaf", 0x07A5F495u);
            auto* paf_fread = nids.lookup("scePaf", 0x503BA324u);
            EXPECT_EQ(paf_fputc ? paf_fputc->name : "", "sce_paf_private_fputc");
            EXPECT_EQ(paf_fread ? paf_fread->name : "", "sce_paf_private_fread");
            EXPECT_TRUE(paf_fputc && paf_fputc->implemented);
            EXPECT_TRUE(paf_fread && paf_fread->implemented);
        }

        // 2026-12-28 post-merge baseline lock (git history,
        // "Tenth milestone"): firmware-observed (library, NID) pairs whose real
        // handlers were re-verified against anypsp-nid-dump.exe after the
        // community-fork merge (1e02893). The Tenth-milestone cross-library
        // audit flags stub-bound duplicates of these pairs as
        // REAL_ELSEWHERE_GAP candidates; the wiring itself is deferred to the
        // handoff report, so lock the real bindings here to guard the merge
        // result. Every row was confirmed implemented=1 with the exact name in
        // the 30,177-entry registry dump.
        {
            struct {
                const char* lib;
                uint32_t nid;
                const char* name;
            } locked_real[] = {
                {"sceDisplay_driver", 0x1A1A282Fu, "sceDisplayGetBrightness"},
                {"sceDisplay_driver", 0x3A5621E0u, "sceDisplayGetBrightness"},
                {"sceDisplay_driver", 0x43BA0974u, "sceDisplayGetBrightness"},
                {"Kernel_Library", 0x1839852Au, "sceKernelMemcpy"},
                {"Kernel_Library", 0xA089ECA4u, "sceKernelMemset"},
                {"SysMemForKernel", 0x8AE776AFu, "sceKernelMemset"},
                {"UtilsForKernel", 0x39F49610u, "sceKernelGetPTRIG"},
                {"UtilsForKernel", 0x6231A71Du, "sceKernelSetPTRIG"},
                {"sceFont", 0xCA1E6945u, "sceFontGetCharGlyphImage_Clip"},
                {"sceFont", 0xAA3DE7B5u, "sceFontGetShadowInfo"},
                {"sceFont", 0x57FCB733u, "sceFontOpenUserFile"},
                {"sceFont", 0xBB8E7FE6u, "sceFontOpenUserMemory"},
                {"sceMePower_driver", 0xB37562AAu, "sceMePowerControlAvcPower"},
                {"sceMeWrapper_driver", 0xB37562AAu, "sceMePowerControlAvcPower"},
                {"sceMePower_driver", 0x0DEFA6A5u, "sceMePowerSelectAvcClock"},
                {"sceMeWrapper_driver", 0x0DEFA6A5u, "sceMePowerSelectAvcClock"},
                {"sceMeMemory_driver", 0xC4EDA9F4u, "sceMeCalloc"},
                {"sceMeWrapper_driver", 0xC4EDA9F4u, "sceMeCalloc"},
                {"sceMeMemory_driver", 0x92D3BAA1u, "sceMeMalloc"},
                {"sceMeWrapper_driver", 0x92D3BAA1u, "sceMeMalloc"},
                {"SysMemForKernel", 0x13F4A0DEu, "sceKernelPartitionMaxFreeMemSize"},
                {"SysMemForKernel", 0xFAF29F34u, "sceKernelQueryMemoryInfo"},
                {"SysMemForKernel", 0x476F687Au, "sceKernelSetCompilerVersion"},
                {"sceGe_driver", 0xE47E40E4u, "sceGeEdramGetAddr"},
                {"sceGe_user", 0xE47E40E4u, "sceGeEdramGetAddr"},
            };
            for (const auto& c : locked_real) {
                auto* e = nids.lookup(c.lib, c.nid);
                EXPECT_TRUE(e != nullptr);
                if (e) {
                    EXPECT_EQ(e->name, c.name);
                    EXPECT_TRUE(e->implemented);
                    EXPECT_TRUE(e->handler != nullptr);
                }
            }
            // Cross-library duplicates of the same API share one real handler
            // (verified by identical handler addresses in the audit dump).
            struct {
                const char* lib_a;
                uint32_t nid_a;
                const char* lib_b;
                uint32_t nid_b;
            } shared_real[] = {
                {"sceDisplay_driver", 0x3A5621E0u, "sceDisplay_driver", 0x1A1A282Fu},
                {"sceDisplay_driver", 0x43BA0974u, "sceDisplay_driver", 0x1A1A282Fu},
                {"sceGe_user", 0xE47E40E4u, "sceGe_driver", 0xE47E40E4u},
                {"sceMeWrapper_driver", 0xB37562AAu, "sceMePower_driver", 0xB37562AAu},
                {"sceMeWrapper_driver", 0x0DEFA6A5u, "sceMePower_driver", 0x0DEFA6A5u},
                {"sceMeWrapper_driver", 0xC4EDA9F4u, "sceMeMemory_driver", 0xC4EDA9F4u},
                {"sceMeWrapper_driver", 0x92D3BAA1u, "sceMeMemory_driver", 0x92D3BAA1u},
            };
            for (const auto& c : shared_real) {
                auto* a = nids.lookup(c.lib_a, c.nid_a);
                auto* b = nids.lookup(c.lib_b, c.nid_b);
                EXPECT_TRUE(a != nullptr && b != nullptr);
                if (a && b) {
                    EXPECT_EQ(a->handler, b->handler);
                }
            }
        }

        // Export NIDs from the trace are aliased/cataloged as well.
        auto* exp_ctrl = nids.lookup("sceCtrl_driver", 0x121097D5u); // export sceCtrlInit
        auto* src_ctrl = nids.lookup("sceCtrl", 0x3E65A0EAu);
        EXPECT_TRUE(exp_ctrl && src_ctrl && exp_ctrl->handler == src_ctrl->handler);
        EXPECT_EQ(exp_ctrl ? exp_ctrl->name : "", "sceCtrlInit");
        const auto* sine = nids.lookup("scePaf", 0x0054E918u);
        const auto* canonical = nids.lookup("scePaf", 0xE13B6DAEu);
        EXPECT_TRUE(sine && sine->implemented && canonical && sine->handler == canonical->handler);
        if (sine && sine->handler) {
            ctx.f[12] = 1.57079633f;
            sine->handler(&ctx);
            EXPECT_TRUE(ctx.f[0] > 0.99999f && ctx.f[0] <= 1.0f);
        }
        auto* exp_pending = nids.lookup("scePaf", 0x0929EF0Du);
        EXPECT_TRUE(exp_pending && !exp_pending->implemented);
        EXPECT_EQ(exp_pending ? exp_pending->name : "", "scePaf_0929EF0D");
    }

    anypsp::prx::reset_vfs_handles();
    fs::remove_all(tmp_vfs);
}

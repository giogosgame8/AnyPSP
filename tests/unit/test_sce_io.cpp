#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <filesystem>
#include <string>

void run_sce_io_tests() {
    namespace fs = std::filesystem;
    const auto suffix = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("anypsp-io-test-" + std::to_string(suffix));
    anypsp::prx::set_vfs_root(root.string());
    anypsp::nid::NidRegistry nids;
    anypsp::prx::register_all_prx_modules(nids);
    anypsp::GuestMemory mem;
    anypsp::CpuContext ctx;
    ctx.mem = &mem;
    constexpr uint32_t path = 0x08900000u, buf = 0x08901000u, stat = 0x08902000u;
    auto put_path = [&](const std::string& value) {
        mem.write_block(path, value.c_str(), value.size() + 1);
    };
    auto call = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        const auto* entry = nids.lookup("IoFileMgrForUser", anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->handler);
        if (!entry || !entry->handler) return 0xFFFFFFFFu;
        ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = c;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    auto open = [&](const std::string& name, uint32_t flags) {
        put_path(name);
        return call("sceIoOpen", path, flags);
    };
    auto path_call = [&](const char* name, const std::string& value) {
        put_path(value);
        return call(name, path);
    };
    mem.write_block(buf, "abcdef", 6);
    uint32_t fd = open("ms0:/track.bin", 0x602);
    EXPECT_TRUE(fd < 0x80000000u);
    EXPECT_EQ(call("sceIoWrite", fd, buf, 6), 6u);
    EXPECT_EQ(call("sceIoClose", fd), 0u);
    // A write-only open must preserve the tail unless O_TRUNC was requested.
    fd = open("ms0:/track.bin", 2);
    mem.write_block(buf, "XY", 2);
    EXPECT_EQ(call("sceIoWrite", fd, buf, 2), 2u);
    EXPECT_EQ(call("sceIoClose", fd), 0u);
    const uint32_t first_fd = fd;
    EXPECT_TRUE(open("ms0:/track.bin", 0xA02) >= 0x80000000u);
    fd = open("ms0:/track.bin", 0x102);
    EXPECT_EQ(fd, first_fd);
    mem.write_block(buf, "!", 1);
    EXPECT_EQ(call("sceIoWrite", fd, buf, 1), 1u);
    EXPECT_EQ(call("sceIoClose", fd), 0u);
    fd = open("ms0:/track.bin", 1);
    EXPECT_EQ(call("sceIoRead", fd, buf, 7), 7u);
    EXPECT_EQ(mem.read_cstr(buf, 7), std::string("XYcdef!"));
    EXPECT_EQ(call("sceIoRead", fd, buf, 1), 0u);
    EXPECT_EQ(call("sceIoLseek32", fd, static_cast<uint32_t>(-2), 2), 5u);
    EXPECT_EQ(call("sceIoRead", fd, buf, 2), 2u);
    EXPECT_EQ(mem.read_cstr(buf, 2), std::string("f!"));
    EXPECT_TRUE(call("sceIoLseek32", fd, 0, 9) >= 0x80000000u);
    EXPECT_TRUE(call("sceIoRead", fd, 0, 0xFFFFFFFFu) >= 0x80000000u);
    EXPECT_EQ(call("sceIoLseek32", fd, 0, 1), 7u);
    ctx.r[8] = 2; // whence is the fifth argument: $t0 in the PSP's EABI
    ctx.r[7] = 0xFFFFFFFFu;
    EXPECT_EQ(call("sceIoLseek", fd, 0, 0xFFFFFFFDu), 4u);
    EXPECT_EQ(ctx.r[3], 0u);
    EXPECT_EQ(call("sceIoClose", fd), 0u);

    // Completed async operations remain pending until the result is collected.
    put_path("ms0:/track.bin");
    fd = call("sceIoOpenAsync", path, 1);
    EXPECT_TRUE(fd < 0x80000000u);
    EXPECT_EQ(call("sceIoRead", fd, buf, 1), 0x80020329u);
    EXPECT_EQ(call("sceIoGetAsyncStat", fd, 1, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat), fd);
    EXPECT_EQ(call("sceIoReadAsync", fd, buf, 3), 0u);
    EXPECT_EQ(call("sceIoReadAsync", fd, buf, 1), 0x80020329u);
    EXPECT_EQ(call("sceIoPollAsync", fd, 0), 0x8001000Eu);
    EXPECT_EQ(call("sceIoWaitAsync", fd, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat), 3u);
    EXPECT_EQ(mem.read_cstr(buf, 3), std::string("XYc"));
    EXPECT_EQ(call("sceIoPollAsync", fd, stat), 0x8002032Au);
    EXPECT_EQ(call("sceIoCloseAsync", fd), 0u);
    EXPECT_EQ(call("sceIoWaitAsyncCB", fd, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat), 0u);
    EXPECT_TRUE(call("sceIoClose", fd) >= 0x80000000u);
    put_path("ms0:/missing.bin");
    fd = call("sceIoOpenAsync", path, 1);
    EXPECT_TRUE(fd < 0x80000000u);
    EXPECT_EQ(call("sceIoWaitAsync", fd, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat), 0x80010002u);
    EXPECT_EQ(mem.read_u32(stat + 4), 0xFFFFFFFFu);
    EXPECT_TRUE(call("sceIoPollAsync", fd, stat) >= 0x80000000u);

    // Change size, modification time and the read-only attribute.
    put_path("ms0:/track.bin");
    for (uint32_t i = 0; i < 88; ++i) mem.write_u8(stat + i, 0);
    mem.write_u32(stat + 8, 3);
    mem.write_u16(stat + 48, 2020); mem.write_u16(stat + 50, 2);
    mem.write_u16(stat + 52, 29); mem.write_u16(stat + 54, 12);
    mem.write_u16(stat + 56, 34); mem.write_u16(stat + 58, 56);
    mem.write_u32(stat + 60, 123000);
    EXPECT_EQ(call("sceIoChstat", path, stat, 0x24), 0u);
    EXPECT_EQ(call("sceIoGetstat", path, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat + 8), 3u);
    EXPECT_EQ(mem.read_u16(stat + 48), 2020u);
    EXPECT_EQ(mem.read_u16(stat + 52), 29u);
    EXPECT_EQ(mem.read_u32(stat + 60), 123000u);
    mem.write_u32(stat + 4, 0x21);
    EXPECT_EQ(call("sceIoChstat", path, stat, 2), 0u);
    EXPECT_EQ(call("sceIoGetstat", path, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat + 4) & 1u, 1u);
    mem.write_u32(stat + 4, 0x20);
    EXPECT_EQ(call("sceIoChstat", path, stat, 2), 0u);
    mem.write_u16(stat + 50, 13);
    EXPECT_EQ(call("sceIoChstat", path, stat, 0x20), 0x80010016u);

    put_path("ms0:/track.bin");
    EXPECT_EQ(call("sceIoGetstat", path, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat) & 0xF000u, 0x2000u);
    EXPECT_EQ(mem.read_u32(stat + 4), 0x20u);
    EXPECT_EQ(mem.read_u32(stat + 8), 3u);
    EXPECT_TRUE(mem.read_u16(stat + 48) >= 1970u);
    EXPECT_EQ(mem.read_u32(stat + 64), 0u);

    EXPECT_EQ(path_call("sceIoMkdir", "ms0:/Music"), 0u);
    EXPECT_TRUE(path_call("sceIoMkdir", "ms0:/Music") >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoMkdir", "ms0:/missing/child") >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoRemove", "ms0:/Music") >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoRmdir", "ms0:/track.bin") >= 0x80000000u);
    EXPECT_EQ(path_call("sceIoChdir", "ms0:/Music"), 0u);
    fd = open("song.mp3", 0x202);
    EXPECT_TRUE(fd < 0x80000000u);
    EXPECT_EQ(call("sceIoClose", fd), 0u);
    EXPECT_TRUE(open("../../escape", 0x202) >= 0x80000000u);
    EXPECT_EQ(path_call("sceIoChdir", "ms0:/"), 0u);
    put_path("ms0:/Music");
    EXPECT_EQ(call("sceIoGetstat", path, stat), 0u);
    EXPECT_EQ(mem.read_u32(stat) & 0xF000u, 0x1000u);
    EXPECT_EQ(mem.read_u32(stat + 4), 0x10u);
    uint32_t dir = call("sceIoDopen", path);
    EXPECT_TRUE(dir < 0x80000000u);
    mem.write_u32(stat + 344, 0x12345678u);
    EXPECT_TRUE(call("sceIoDread", dir, 0) >= 0x80000000u);
    EXPECT_EQ(call("sceIoDread", dir, stat), 1u);
    EXPECT_EQ(mem.read_cstr(stat + 88), std::string("song.mp3"));
    EXPECT_EQ(mem.read_u32(stat + 344), 0x12345678u);
    EXPECT_EQ(call("sceIoDread", dir, stat), 0u);
    EXPECT_EQ(call("sceIoDclose", dir), 0u);
    EXPECT_TRUE(call("sceIoDclose", dir) >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoRmdir", "ms0:/Music") >= 0x80000000u);
    EXPECT_EQ(path_call("sceIoRemove", "ms0:/Music/song.mp3"), 0u);
    EXPECT_EQ(path_call("sceIoRmdir", "ms0:/Music"), 0u);
    EXPECT_EQ(path_call("sceIoRemove", "ms0:/track.bin"), 0u);
    anypsp::prx::set_vfs_root({});
    std::error_code ec;
    fs::remove_all(root, ec);
}

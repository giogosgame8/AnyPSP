#include "libs/nid/nid_registry.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include "unit/test_framework.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <cstring>
#include <utility>

namespace {

constexpr size_t kSector = 2048;

/// A drive of a program: every function notes its name and its arguments after the block.
std::string g_drive_calls;
uint32_t g_drive_answer = 0;
template <char Name, int Path, int Numbers>
void drive_function(anypsp::CpuContext* ctx) {
    g_drive_calls += Name;
    for (int i = 1; i <= Path; ++i) g_drive_calls += "'" + ctx->mem->read_cstr(ctx->r[4 + i]) + "'";
    for (int i = 1; i <= Numbers; ++i) g_drive_calls += std::to_string(ctx->r[4 + Path + i]) + ",";
    if constexpr (Name == 'o') ctx->mem->write_u32(ctx->r[4] + 16u, 333u); // stays with the file
    if constexpr (Name == 'r') {
        g_drive_calls += std::to_string(ctx->mem->read_u32(ctx->r[4] + 16u)) + "," + std::to_string(ctx->mem->read_u32(ctx->r[4] + 4u));
    }
    g_drive_calls += " ";
    ctx->r[2] = g_drive_answer;
    ctx->r[3] = Name == 's' ? 1u : 0u;
}

template <typename Call, typename PutPath>
void added_drive_tests(anypsp::CpuContext& ctx, anypsp::GuestMemory& mem, const anypsp::nid::NidRegistry& nids, Call call,
                       PutPath put_path) {
    using anypsp::GuestFunc;
    constexpr uint32_t kCode = 0x08A00000u, kDriver = 0x08A10000u, kTable = 0x08A10100u, kName = 0x08A10200u;
    const std::pair<uint32_t, GuestFunc> functions[] = {
        {0, &drive_function<'i', 0, 0>}, {1, &drive_function<'e', 0, 0>}, {2, &drive_function<'o', 1, 2>},
        {3, &drive_function<'c', 0, 0>}, {4, &drive_function<'r', 0, 2>}, {6, &drive_function<'s', 0, 4>},
        {9, &drive_function<'m', 1, 1>}, {11, &drive_function<'d', 1, 0>}, {12, &drive_function<'q', 0, 0>},
        {13, &drive_function<'n', 0, 1>}, {16, &drive_function<'v', 2, 0>}, {20, &drive_function<'x', 1, 5>}};
    anypsp::DispatchTable table;
    for (const auto& [index, function] : functions) {
        table.register_function(kCode + index * 4u, function);
        mem.write_u32(kTable + index * 4u, kCode + index * 4u);
    }
    auto* const previous = std::exchange(ctx.dispatch_table, &table);
    const uint32_t stack = std::exchange(ctx.r[29], 0x09F00000u);
    const auto kernel = [&](const char* name, uint32_t argument) {
        ctx.r[4] = argument;
        nids.lookup("IoFileMgrForKernel", anypsp::nid::compute_nid(name))->handler(&ctx);
        return ctx.r[2];
    };
    const auto calls = [] { return std::exchange(g_drive_calls, std::string()); };
    mem.write_block(kName, "Test", 5);
    mem.write_u32(kDriver, kName);
    mem.write_u32(kDriver + 16u, kTable);
    calls();
    g_drive_answer = 0x80010005u;
    EXPECT_EQ(kernel("sceIoAddDrv", kDriver), 0x80010005u); // did not start, so it is not there
    EXPECT_EQ(call("sceIoOpen", put_path("test0:/a"), 1u, 0u), 0x80020321u);
    g_drive_answer = 0;
    EXPECT_EQ(kernel("sceIoAddDrv", kDriver), 0u);
    EXPECT_EQ(kernel("sceIoAddDrv", kDriver), 0x8002032Bu);
    EXPECT_EQ(calls(), std::string("i i "));

    const uint32_t fd = call("sceIoOpen", put_path("test5:/path/to/../file"), 0x201u, 0777u);
    EXPECT_TRUE(fd >= 3u && fd < 64u);
    g_drive_answer = 7;
    EXPECT_EQ(call("sceIoRead", fd, 0x08A20000u, 16u), 7u);
    EXPECT_EQ(call("sceIoWrite", fd, 0x08A20000u, 16u), 0x80020323u); // not opened for writing
    ctx.r[7] = 2;
    ctx.r[8] = 1;
    call("sceIoLseek", fd, 0u, 9u);
    EXPECT_EQ(ctx.r[2], 7u);
    EXPECT_EQ(ctx.r[3], 1u);
    EXPECT_EQ(call("sceIoClose", fd, 0u, 0u), 0u);
    EXPECT_EQ(call("sceIoClose", fd, 0u, 0u), 0x80020323u);
    EXPECT_EQ(calls(), std::string("o'/path/to/../file'513,511, r144834560,16,333,5 s0,9,2,1, c "));

    g_drive_answer = 1;
    const uint32_t folder = call("sceIoDopen", put_path("test0:/"), 0u, 0u);
    EXPECT_EQ(call("sceIoDread", folder, 0x08A20000u, 0u), 1u);
    EXPECT_EQ(call("sceIoDclose", folder, 0u, 0u), 0u);
    EXPECT_EQ(call("sceIoDclose", folder, 0u, 0u), 0x80020323u);
    EXPECT_EQ(call("sceIoMkdir", put_path("TEST0:/new"), 7u, 0u), 1u);
    EXPECT_EQ(call("sceIoRemove", put_path("test0:/new"), 0u, 0u), 0x80020325u); // the drive has no function for it
    mem.write_block(kName + 16u, "other", 6);
    EXPECT_EQ(call("sceIoRename", put_path("test0:/new"), kName + 16u, 0u), 1u);
    ctx.r[7] = 3;
    ctx.r[8] = 4;
    ctx.r[9] = 5;
    EXPECT_EQ(call("sceIoDevctl", put_path("test0:"), 1u, 2u), 1u);
    EXPECT_EQ(calls(), std::string("d'/' n144834560, q m'/new'7, v'/new''other' x''1,2,3,4,5, "));

    // The number that sceIoSync passes on is on the stack.
    EXPECT_EQ(call("sceIoSync", put_path("test0:"), 9u, 0u), 1u);
    EXPECT_EQ(mem.read_u32(0x09EFFFF0u), 9u);
    EXPECT_EQ(calls(), "x''256," + std::to_string(0x09EFFFF0u) + ",4,0,0, ");
    EXPECT_EQ(call("sceIoSync", put_path("ms0:"), 0u, 0u), 0u);
    EXPECT_EQ(call("sceIoSync", put_path("nodrive0:"), 0u, 0u), 0x80020321u);

    // A file outlives its drive, but all it can do is close.
    const uint32_t orphan = call("sceIoOpen", put_path("test0:/a"), 1u, 0u);
    EXPECT_EQ(kernel("sceIoDelDrv", put_path("test")), 0u);
    EXPECT_TRUE((call("sceIoRead", orphan, 0x08A20000u, 16u) & 0x80000000u) != 0u);
    EXPECT_EQ(call("sceIoClose", orphan, 0u, 0u), 0u);
    EXPECT_EQ(kernel("sceIoDelDrv", put_path("test")), 0x80020321u);
    EXPECT_EQ(calls(), std::string("o'/a'1,0, e "));
    ctx.dispatch_table = previous;
    ctx.r[29] = stack;
}

/// Directory record of an ISO 9660 disc.
std::string disc_record(const std::string& name, uint32_t sector, uint32_t size, bool directory) {
    std::string record(33 + name.size() + (name.size() + 1) % 2, '\0');
    record[0] = static_cast<char>(record.size());
    for (int i = 0; i < 4; ++i) {
        record[2 + i] = static_cast<char>(sector >> (8 * i));
        record[10 + i] = static_cast<char>(size >> (8 * i));
    }
    record[18] = 108; // 2008-02-03
    record[19] = 2;
    record[20] = 3;
    record[25] = directory ? 2 : 0;
    record[32] = static_cast<char>(name.size());
    record.replace(33, name.size(), name);
    return record;
}

/// A disc with the file GAME/DATA.BIN of 3000 bytes in sector 20.
std::string make_disc() {
    std::string disc(22 * kSector, '\0');
    const auto put = [&](size_t sector, const std::string& data) { disc.replace(sector * kSector, data.size(), data); };
    const std::string self(1, '\0'), parent(1, '\1');
    std::string volume = "\1CD001\1";
    volume.resize(156);
    volume[140] = 17;
    put(17, "folders");
    put(16, volume + disc_record(self, 18, kSector, true));
    put(18, disc_record(self, 18, kSector, true) + disc_record(parent, 18, kSector, true) +
                disc_record("GAME", 19, kSector, true));
    put(19, disc_record(self, 19, kSector, true) + disc_record(parent, 18, kSector, true) +
                disc_record("DATA.BIN;1", 20, 3000, false));
    std::string data(3000, '\0');
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>(i * 7 + i / 256);
    put(20, data);
    return disc;
}

/// The same disc as a CSO file. Even blocks are stored as they are, odd ones as deflate data.
std::string make_compressed_disc(const std::string& disc) {
    const auto le32 = [](uint32_t value) {
        std::string out;
        for (int i = 0; i < 4; ++i) out += static_cast<char>(value >> (8 * i));
        return out;
    };
    const uint32_t blocks = static_cast<uint32_t>(disc.size() / kSector);
    uint32_t offset = 24 + (blocks + 1) * 4;
    std::string index, data;
    for (uint32_t i = 0; i < blocks; ++i) {
        const bool stored = i % 2 == 0;
        index += le32(offset | (stored ? 0x80000000u : 0u));
        // An uncompressed deflate block: final, length 0x0800 and its complement.
        const std::string block = (stored ? std::string() : std::string("\x01\x00\x08\xff\xf7", 5)) +
                                  disc.substr(i * kSector, kSector);
        data += block;
        offset += static_cast<uint32_t>(block.size());
    }
    return "CISO" + le32(24) + le32(static_cast<uint32_t>(disc.size())) + le32(0) + le32(kSector) + le32(1) + index +
           le32(offset) + data;
}

void write_file(const std::filesystem::path& path, const std::string& data) {
    std::ofstream(path, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}

template <typename Call, typename PutPath>
void disc_tests(anypsp::CpuContext& ctx, anypsp::GuestMemory& mem, Call call, PutPath put_path, const std::string& disc) {
    constexpr uint32_t path = 0x08900000u, buf = 0x08901000u, stat = 0x08902000u;
    put_path("disc0:/game/data.bin");
    EXPECT_EQ(call("sceIoGetstat", path, stat, 0u), 0u);
    EXPECT_EQ(mem.read_u32(stat + 8), 3000u);
    EXPECT_EQ(mem.read_u32(stat + 64), 20u);
    EXPECT_EQ(mem.read_u16(stat + 16), 2008u);
    EXPECT_EQ(call("sceIoOpen", path, 2u, 0u), 0x8001001Eu); // a disc cannot be written
    uint32_t fd = call("sceIoOpen", path, 1u, 0u);
    EXPECT_EQ(call("sceIoLseek32", fd, 2000u, 0u), 2000u);
    EXPECT_EQ(call("sceIoRead", fd, buf, 0x1000u), 1000u); // across sectors, up to the end
    EXPECT_EQ(mem.read_cstr(buf, 1), disc.substr(20 * kSector + 2000, 1));
    EXPECT_TRUE(std::equal(mem.host_ptr(buf, 1000), mem.host_ptr(buf, 1000) + 1000,
                           reinterpret_cast<const uint8_t*>(disc.data()) + 20 * kSector + 2000));
    EXPECT_EQ(call("sceIoRead", fd, buf, 16u), 0u);
    EXPECT_EQ(call("sceIoClose", fd, 0u, 0u), 0u);
    // By sector, and the raw disc counted in sectors.
    put_path("disc0:/sce_lbn0x14_size0x10");
    fd = call("sceIoOpen", path, 1u, 0u);
    EXPECT_EQ(call("sceIoRead", fd, buf, 0x100u), 0x10u);
    EXPECT_EQ(mem.read_u8(buf + 1), 7u);
    EXPECT_EQ(call("sceIoClose", fd, 0u, 0u), 0u);
    for (const char* same : {"umd0000:", "UMD0:"}) {
        put_path(same);
        fd = call("sceIoOpen", path, 1u, 0u);
        EXPECT_TRUE(fd < 0x80000000u);
        call("sceIoClose", fd, 0u, 0u);
    }
    put_path("umd0:");
    fd = call("sceIoOpen", path, 1u, 0u);
    EXPECT_EQ(call("sceIoLseek32", fd, 0u, 2u), 22u);
    EXPECT_EQ(call("sceIoLseek32", fd, 16u, 0u), 16u);
    EXPECT_EQ(call("sceIoRead", fd, buf, 1u), 1u);
    EXPECT_EQ(mem.read_cstr(buf + 1, 5), std::string("CD001"));
    EXPECT_EQ(call("sceIoClose", fd, 0u, 0u), 0u);
    // Commands for files of the disc. The structure of a seek is read whole although games give 4 as its size, and the
    // end of the file is its limit (PPSSPP).
    put_path("disc0:/GAME/DATA.BIN");
    fd = call("sceIoOpen", path, 1u, 0u);
    const auto control = [&](uint32_t command, uint32_t in, uint32_t in_size, uint32_t out, uint32_t out_size) {
        ctx.r[7] = in_size; ctx.r[8] = out; ctx.r[9] = out_size;
        return call("sceIoIoctl", fd, command, in);
    };
    constexpr uint32_t kSeek = 0x01010005u, kTell = 0x01020004u, kTable = 0x01020002u, kAhead = 0x0101000Au;
    const auto seek_to = [&](uint32_t offset, uint32_t size) {
        for (uint32_t i = 0; i < 4; ++i) mem.write_u32(stat + i * 4, i == 0 ? offset : 0u);
        return control(kSeek, stat, size, 0u, 0u);
    };
    EXPECT_EQ(seek_to(2990u, 4u), 0u);
    EXPECT_EQ(seek_to(3001u, 16u), 0x80010005u);
    EXPECT_EQ(seek_to(1u, 0u), 0x80010016u);
    EXPECT_EQ(control(kTell, 0u, 0u, buf, 4u), 0u);
    EXPECT_EQ(mem.read_u32(buf), 2990u);
    EXPECT_EQ(control(kTable, 0u, 0u, buf, 7u), 0u);
    EXPECT_EQ(mem.read_cstr(buf, 7), std::string("folders"));
    EXPECT_EQ(control(kAhead, stat, 4u, 0u, 0u), 0u);
    EXPECT_EQ(control(kAhead, 0u, 0u, 0u, 0u), 0x80010016u);
    EXPECT_EQ(call("sceIoClose", fd, 0u, 0u), 0u);
    put_path("disc0:/GAME");
    EXPECT_EQ(call("sceIoOpen", path, 1u, 0u), 0x8001000Du);
    const uint32_t dir = call("sceIoDopen", path, 0u, 0u);
    EXPECT_EQ(call("sceIoDread", dir, stat, 0u), 1u);
    EXPECT_EQ(mem.read_cstr(stat + 88), std::string("DATA.BIN"));
    EXPECT_EQ(call("sceIoDread", dir, stat, 0u), 0u);
    EXPECT_EQ(call("sceIoDclose", dir, 0u, 0u), 0u);
    put_path("disc0:/GAME/NONE");
    EXPECT_EQ(call("sceIoOpen", path, 1u, 0u), 0x80010002u);
}

} // namespace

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
        return path;
    };
    auto call_in = [&](const char* library, const char* name, uint32_t a, uint32_t b, uint32_t c) {
        const auto* entry = nids.lookup(library, anypsp::nid::compute_nid(name));
        EXPECT_TRUE(entry && entry->handler);
        if (!entry || !entry->handler) return 0xFFFFFFFFu;
        ctx.r[4] = a; ctx.r[5] = b; ctx.r[6] = c;
        entry->handler(&ctx);
        return ctx.r[2];
    };
    auto call = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        return call_in("IoFileMgrForUser", name, a, b, c);
    };
    auto thread_folder = [&](uint32_t thread) { return call_in("IoFileMgrForKernel", "sceIoGetThreadCwd", thread, stat, 64); };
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
    EXPECT_EQ(call("sceIoPollAsync", fd, 0), 0x800200D3u);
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
    EXPECT_EQ(mem.read_u16(stat + 58), 56u);
    EXPECT_EQ(mem.read_u32(stat + 60), 0u); // FAT keeps steps of two seconds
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

    // Drives can lose their names and get others.
    const auto assign = [&](const char* name, const char* block, const char* system) {
        uint32_t texts[3] = {};
        uint32_t at = buf + 0x100u;
        for (const auto& [slot, text] : {std::pair{0, name}, std::pair{1, block}, std::pair{2, system}}) {
            if (!text) continue;
            mem.write_block(at, text, std::strlen(text) + 1u);
            texts[slot] = at;
            at += 0x20u;
        }
        return call("sceIoAssign", texts[0], texts[1], texts[2]);
    };
    EXPECT_EQ(assign("ms0:", "msstor0p1:", "fatms0:"), 0x80020326u);
    EXPECT_EQ(assign("card0:", "msstor0p1:", "fatms0:"), 0u);
    EXPECT_EQ(call("sceIoGetstat", put_path("card0:/track.bin"), stat), 0u);
    EXPECT_EQ(path_call("sceIoUnassign", "ms0:"), 0u);
    EXPECT_EQ(path_call("sceIoUnassign", "ms0:"), 0x80020321u);
    EXPECT_EQ(call("sceIoGetstat", put_path("ms0:/track.bin"), stat), 0x80020321u);
    EXPECT_EQ(call("sceIoGetstat", put_path("fatms0:/track.bin"), stat), 0u);
    EXPECT_EQ(assign("ms0:", "lflash0:0,0", "fatms0:"), 0x80020321u);
    EXPECT_EQ(assign("ms0:", "msstor0p1:", "nothing0:"), 0x80020321u);
    EXPECT_EQ(assign("ms0:", nullptr, "fatms0:"), 0x80020321u);
    EXPECT_EQ(assign("ms0:", "msstor0p1:", "fatms0:"), 0u);
    EXPECT_EQ(path_call("sceIoUnassign", "card0:"), 0u);
    EXPECT_EQ(call("sceIoGetstat", put_path("card0:/track.bin"), stat), 0x80020321u);
    EXPECT_EQ(call("sceIoGetstat", put_path("ms0:/track.bin"), stat), 0u);

    EXPECT_EQ(path_call("sceIoMkdir", "ms0:/Music"), 0u);
    EXPECT_TRUE(path_call("sceIoMkdir", "ms0:/Music") >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoMkdir", "ms0:/missing/child") >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoRemove", "ms0:/Music") >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoRmdir", "ms0:/track.bin") >= 0x80000000u);
    // A thread has no folder until it chooses one, and the folder belongs to that thread alone.
    EXPECT_EQ(open("song.mp3", 0x202), 0x8002032Cu);
    EXPECT_EQ(thread_folder(0), 0u);
    EXPECT_EQ(path_call("sceIoChdir", "Music"), 0x8002032Cu);
    EXPECT_EQ(path_call("sceIoChdir", "nowhere0:/Music"), 0x80020321u);
    EXPECT_EQ(path_call("sceIoChdir", "ms0:/Music"), 0u);
    EXPECT_EQ(thread_folder(0), 11u);
    EXPECT_EQ(mem.read_cstr(stat), std::string("ms0:/Music"));
    EXPECT_EQ(thread_folder(0x7FFF), 0u); // no such thread
    EXPECT_EQ(call_in("IoFileMgrForKernel", "sceIoChangeThreadCwd", 0x7FFF, put_path("ms0:/"), 0), 0x80020190u);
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
    for (const char* name : {".", "..", "song.mp3"}) {
        EXPECT_EQ(call("sceIoDread", dir, stat), 1u);
        EXPECT_EQ(mem.read_cstr(stat + 88), std::string(name));
    }
    EXPECT_EQ(mem.read_u32(stat + 344), 0x12345678u);
    EXPECT_EQ(call("sceIoDread", dir, stat), 0u);
    EXPECT_EQ(call("sceIoDclose", dir), 0u);
    EXPECT_TRUE(call("sceIoDclose", dir) >= 0x80000000u);
    EXPECT_TRUE(path_call("sceIoRmdir", "ms0:/Music") >= 0x80000000u);
    EXPECT_EQ(path_call("sceIoRemove", "ms0:/Music/song.mp3"), 0u);
    EXPECT_EQ(path_call("sceIoRmdir", "ms0:/Music"), 0u);
    EXPECT_EQ(path_call("sceIoRemove", "ms0:/track.bin"), 0u);

    // Files are found without regard to case and by the short names of the memory stick.
    fd = open("ms0:/A long name.text", 0x202);
    EXPECT_EQ(call("sceIoClose", fd), 0u);
    for (const char* name : {"ms0:/a LONG name.TEXT", "ms0:/ALONGN~1.TEX", "MS0:/A long name.text"}) {
        fd = open(name, 1);
        EXPECT_TRUE(fd < 0x80000000u);
        EXPECT_EQ(call("sceIoClose", fd), 0u);
    }
    EXPECT_EQ(open("ms0:/ALONGN~2.TEX", 1), 0x80010002u);
    EXPECT_EQ(open("nodevice:/file", 1), 0x80020321u);

    added_drive_tests(ctx, mem, nids, call, put_path);

    const std::string disc = make_disc();
    write_file(root / "disc0.iso", disc);
    write_file(root / "other.cso", make_compressed_disc(disc));
    write_file(root / "bad.iso", std::string(40000, 'x'));
    write_file(root / "short.cso", make_compressed_disc(disc).substr(0, 60));
    anypsp::prx::set_vfs_root(root.string()); // takes disc0.iso
    disc_tests(ctx, mem, call, put_path, disc);
    anypsp::prx::set_disc_image((root / "other.cso").string());
    disc_tests(ctx, mem, call, put_path, disc);
    for (const char* name : {"bad.iso", "short.cso", "missing.iso"}) {
        bool refused = false;
        try { anypsp::prx::set_disc_image((root / name).string()); }
        catch (const std::runtime_error&) { refused = true; }
        EXPECT_TRUE(refused);
    }
    anypsp::prx::set_vfs_root({});
    std::error_code ec;
    fs::remove_all(root, ec);
}

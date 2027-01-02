// Libraries that custom firmware and homebrew tools add to a PSP: SystemCtrl,
// KUBridge, the user C library ARK-4 exports, and PRX libraries that ship with
// them. Names, NIDs and behaviour come from the public sources of ARK-4,
// PRO CFW, Adrenaline and PSPLINK.
//
// Exports that patch firmware code in place have no counterpart in a static
// recompilation and stay unimplemented. The program's own code can be patched.
#include "libs/nid/sha1.hpp"
#include "libs/prx/guest_call.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "runtime/dispatch.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

constexpr uint32_t kFailed = 0xFFFFFFFFu;
constexpr uint32_t kUmdFileSize = 256;
constexpr uint32_t kSeConfigSize = 0x40;
constexpr uint32_t kSeConfigUsed = 34; // what sctrlSESetConfig takes over, as of ARK 4.18
constexpr uint32_t kArkConfigSize = 148;
constexpr uint32_t kConfigMagic = 0xB00B1E55u;

struct State {
    uint32_t program = 0;    // the blocks below are in its memory
    uint32_t se_config = 0;  // guest copies of the settings, which programs may also change in place
    uint32_t ark_config = 0;
    uint32_t umd_file = 0;  // guest copy handed out by sctrlSEGetUmdFile
    uint32_t umd_index = 0; // sctrlSESetBootConfFileIndex
    uint32_t disc_type = 0;
    uint32_t start_module_handler = 0;
    uint32_t start_module_extra = 0;
    uint32_t user_level = 4; // user mode, as sceKernelGetUserLevel reports it
    uint32_t devkit_version = 0x06060010;
    uint32_t init_apitype = 0x141; // game started from the memory stick
    uint32_t init_filename = 0;
    uint32_t init_key_config = 0x200; // game mode
};
State g_state;
std::map<uint32_t, uint32_t> g_blocks; // address given out -> memory block id

uint32_t call_by_name(CpuContext* ctx, const char* library, const char* name, std::initializer_list<uint32_t> args) {
    return call_export(ctx, library, nid::compute_nid(name), args);
}

// --- memory -------------------------------------------------------------------

/// A block of the user partition, freed through the address inside it.
uint32_t allocate(CpuContext* ctx, uint32_t size, uint32_t alignment) {
    if (!ctx->mem || !size || !alignment || (alignment & (alignment - 1)) || size > USER_RAM_SIZE || alignment > USER_RAM_SIZE)
        return 0;
    const uint32_t name = ctx->r[29] - 16u;
    ctx->mem->write_u8(name, 0);
    const uint32_t id = call_by_name(ctx, "SysMemUserForUser", "sceKernelAllocPartitionMemory", {2, name, 1, size + alignment, 0});
    if (static_cast<int32_t>(id) < 0) return 0;
    const uint32_t base = call_by_name(ctx, "SysMemUserForUser", "sceKernelGetBlockHeadAddr", {id});
    if (!base) return 0;
    const uint32_t address = (base + alignment - 1) & ~(alignment - 1);
    g_blocks[address] = id;
    return address;
}
void cfw_malloc(CpuContext* ctx) { ctx->r[2] = allocate(ctx, ctx->r[4], 64); }
void cfw_memalign(CpuContext* ctx) { ctx->r[2] = allocate(ctx, ctx->r[5], ctx->r[4]); }
void cfw_free(CpuContext* ctx) {
    const auto it = g_blocks.find(ctx->r[4]);
    if (it == g_blocks.end()) return;
    call_by_name(ctx, "SysMemUserForUser", "sceKernelFreePartitionMemory", {it->second});
    g_blocks.erase(it);
}

/// atob(text, int* result): a decimal number.
void cfw_atob(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    const long long value = std::strtoll(ctx->mem->read_cstr(ctx->r[4], 64).c_str(), nullptr, 10);
    ctx->r[2] = static_cast<uint32_t>(std::clamp<long long>(value, INT32_MIN, INT32_MAX));
    if (ctx->r[5]) ctx->mem->write_u32(ctx->r[5], ctx->r[2]);
}

// --- decompression ------------------------------------------------------------

/// (dest, src, size) in SystemCtrl, (dest, size, src, next) in the kernel.
void inflate_with(CpuContext* ctx, const char* kernel_name) {
    call_by_name(ctx, "UtilsForKernel", kernel_name, {ctx->r[4], ctx->r[6], ctx->r[5], 0});
}
void sctrl_deflate(CpuContext* ctx) { inflate_with(ctx, "sceKernelDeflateDecompress"); }
void sctrl_gzip(CpuContext* ctx) { inflate_with(ctx, "sceKernelGzipDecompress"); }

/// LZ4_decompress_fast(src, dest, size of dest): returns the bytes read, or a
/// negative number for a stream that would write outside dest.
void lz4_decompress(CpuContext* ctx) {
    const uint32_t src = ctx->r[4], dest = ctx->r[5], size = ctx->r[6];
    ctx->r[2] = kFailed;
    if (!ctx->mem || !src || !dest || size > USER_RAM_SIZE) return;
    try {
        auto& mem = *ctx->mem;
        uint32_t in = src, out = 0;
        const auto length = [&](uint32_t nibble) {
            uint64_t n = nibble;
            if (nibble == 15) {
                uint8_t more;
                do { more = mem.read_u8(in++); n += more; } while (more == 255 && n <= USER_RAM_SIZE);
            }
            return n;
        };
        for (;;) {
            const uint32_t token = mem.read_u8(in++);
            const uint64_t literals = length(token >> 4);
            if (literals > size - out) return;
            for (uint64_t i = 0; i < literals; ++i) mem.write_u8(dest + out++, mem.read_u8(in++));
            if (out == size) break; // the last sequence has no match
            const uint32_t offset = mem.read_u8(in) | (static_cast<uint32_t>(mem.read_u8(in + 1)) << 8);
            in += 2;
            const uint64_t match = length(token & 15u) + 4;
            if (offset == 0 || offset > out || match > size - out) return;
            for (uint64_t i = 0; i < match; ++i, ++out) mem.write_u8(dest + out, mem.read_u8(dest + out - offset));
        }
        ctx->r[2] = in - src;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = kFailed;
    }
}

// --- SystemCtrl settings --------------------------------------------------------

/// Blocks of the program before this one are gone.
void forget_old_blocks() {
    if (std::exchange(g_state.program, program_number()) != program_number())
        g_state.umd_file = g_state.se_config = g_state.ark_config = 0;
}

void get_umd_file(CpuContext* ctx) {
    forget_old_blocks();
    if (!g_state.umd_file && ctx->mem) {
        g_state.umd_file = allocate(ctx, kUmdFileSize, 64);
        if (g_state.umd_file) ctx->mem->write_u8(g_state.umd_file, 0);
    }
    ctx->r[2] = g_state.umd_file;
}
void set_umd_file(CpuContext* ctx) {
    if (!ctx->mem) return;
    const std::string path = ctx->r[4] ? ctx->mem->read_cstr(ctx->r[4], kUmdFileSize - 1) : std::string();
    get_umd_file(ctx);
    if (g_state.umd_file) ctx->mem->write_block(g_state.umd_file, path.c_str(), path.size() + 1);
    ctx->r[2] = 0;
}
/// kuKernelGetUmdFile(buffer, size)
void ku_get_umd_file(CpuContext* ctx) {
    const uint32_t buffer = ctx->r[4], size = ctx->r[5];
    if (!ctx->mem || !buffer || !size) return;
    std::string path = g_state.umd_file ? ctx->mem->read_cstr(g_state.umd_file, kUmdFileSize) : std::string();
    if (path.size() >= size) path.resize(size - 1);
    ctx->mem->write_block(buffer, path.c_str(), path.size() + 1);
}
void set_boot_index(CpuContext* ctx) { g_state.umd_index = ctx->r[4]; ctx->r[2] = 0; }
void get_boot_index(CpuContext* ctx) { ctx->r[2] = g_state.umd_index; }
void set_disc_type(CpuContext* ctx) { g_state.disc_type = ctx->r[4]; ctx->r[2] = 0; }
void get_disc_type(CpuContext* ctx) { ctx->r[2] = g_state.disc_type; }

/// Puts a structure of settings into the program's memory when it is first wanted.
uint32_t settings_block(CpuContext* ctx, uint32_t& address, const std::vector<uint8_t>& start) {
    forget_old_blocks();
    if (address != 0) return address;
    address = allocate(ctx, static_cast<uint32_t>(start.size()), 64);
    if (address != 0) ctx->mem->write_block(address, start.data(), start.size());
    return address;
}
/// The options of ARK, all at their default 0 after the magic number.
uint32_t se_config(CpuContext* ctx) {
    std::vector<uint8_t> start(kSeConfigSize);
    std::memcpy(start.data(), &kConfigMagic, sizeof(kConfigMagic));
    return settings_block(ctx, g_state.se_config, start);
}
/// ARKConfig: magic, folder[108], name of the exploit[12], launcher[20], mode, recovery.
uint32_t ark_config(CpuContext* ctx) {
    constexpr std::string_view kFolder = "ms0:/PSP/SAVEDATA/ARK_01234/", kStartedBy = "AnyPSP";
    constexpr uint8_t kModePsp = 4;
    std::vector<uint8_t> start(kArkConfigSize);
    std::memcpy(start.data(), &kConfigMagic, sizeof(kConfigMagic));
    std::copy(kFolder.begin(), kFolder.end(), start.begin() + 4);
    std::copy(kStartedBy.begin(), kStartedBy.end(), start.begin() + 112);
    start[144] = kModePsp;
    return settings_block(ctx, g_state.ark_config, start);
}
void copy_guest(CpuContext* ctx, uint32_t to, uint32_t from, uint32_t size) {
    std::memmove(ctx->mem->host_ptr(to, size), ctx->mem->host_ptr(from, size), size);
}
/// Both getters return where the settings are, and copy them when there is a place for it.
void get_settings(CpuContext* ctx, uint32_t from, uint32_t to, uint32_t size) {
    ctx->r[2] = from;
    if (from == 0 || to == 0) return;
    try { copy_guest(ctx, to, from, size); }
    catch (const MemoryAccessError&) { return; }
}
void set_settings(CpuContext* ctx, uint32_t to, uint32_t from, uint32_t size) {
    ctx->r[2] = kFailed;
    if (from == 0 || to == 0) return;
    try { copy_guest(ctx, to, from, size); }
    catch (const MemoryAccessError&) { return; }
    ctx->r[2] = 0;
}
// allocate() uses the argument registers, so the address is read before.
void get_se_config(CpuContext* ctx) { const uint32_t to = ctx->r[4]; get_settings(ctx, se_config(ctx), to, kSeConfigSize); }
void set_se_config(CpuContext* ctx) { const uint32_t from = ctx->r[4]; set_settings(ctx, se_config(ctx), from, kSeConfigUsed); }
void get_se_config_internal(CpuContext* ctx) { ctx->r[2] = se_config(ctx); }
void get_ark_config(CpuContext* ctx) { const uint32_t to = ctx->r[4]; get_settings(ctx, ark_config(ctx), to, kArkConfigSize); }
void set_ark_config(CpuContext* ctx) { const uint32_t from = ctx->r[4]; set_settings(ctx, ark_config(ctx), from, kArkConfigSize); }

/// sctrlHENHijackFunction(trampoline, function, replacement, u32* original): calls of the function go to the
/// replacement. The trampoline of 20 bytes gets its first two instructions and goes on behind them.
void hijack_function(CpuContext* ctx) {
    const uint32_t trampoline = ctx->r[4], function = ctx->r[5], replacement = ctx->r[6], original = ctx->r[7];
    constexpr uint32_t kTrampoline = 20, kPatched = 8, kNop = 0;
    const auto jump = [](uint32_t to) { return 0x08000000u | ((to >> 2) & 0x03FFFFFFu); };
    ctx->r[2] = kFailed;
    if (!ctx->mem || ((trampoline | function | original) & 3u) != 0) return;
    try {
        auto& mem = *ctx->mem;
        mem.host_ptr(trampoline, kTrampoline);
        mem.host_ptr(original, 4);
        const uint32_t first = mem.read_u32(function), second = mem.read_u32(function + 4);
        mem.host_ptr(function, kPatched);
        uint32_t at = trampoline;
        for (const uint32_t instruction : {first, second, kNop, jump(function + kPatched), kNop}) {
            mem.write_u32(at, instruction);
            at += 4;
        }
        mem.write_u32(function, jump(replacement));
        mem.write_u32(function + 4, kNop);
        mem.write_u32(original, trampoline);
        if (ctx->dispatch_table) {
            ctx->dispatch_table->check_code(mem, trampoline, kTrampoline);
            ctx->dispatch_table->check_code(mem, function, kPatched);
        }
        ctx->r[2] = 0;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = kFailed;
    }
}

/// sctrlHENFindFunction(module, library, NID): an address is only there for functions of modules that the program loaded.
/// AnyPSP's own are not in the PSP's memory; those answer 0, as a function that is not found.
void find_function(CpuContext* ctx) {
    const uint32_t module = ctx->r[4], library = ctx->r[5], nid = ctx->r[6];
    ctx->r[2] = 0;
    if (!ctx->mem || !ctx->dispatch_table || module == 0 || library == 0) return;
    try {
        if (!module_loaded(ctx->mem->read_cstr(module, 64))) return;
        if (const uint32_t* found = ctx->dispatch_table->find_export(ctx->mem->read_cstr(library, 64), nid)) ctx->r[2] = *found;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = 0;
    }
}

void set_start_module_handler(CpuContext* ctx) { ctx->r[2] = std::exchange(g_state.start_module_handler, ctx->r[4]); }
void set_start_module_extra(CpuContext* ctx) { ctx->r[2] = std::exchange(g_state.start_module_extra, ctx->r[4]); }
void set_user_level(CpuContext* ctx) { ctx->r[2] = std::exchange(g_state.user_level, ctx->r[4]); }
void get_user_level(CpuContext* ctx) { ctx->r[2] = g_state.user_level; }
void set_devkit_version(CpuContext* ctx) { ctx->r[2] = std::exchange(g_state.devkit_version, ctx->r[4]); }
void set_init_apitype(CpuContext* ctx) { ctx->r[2] = std::exchange(g_state.init_apitype, ctx->r[4]); }
void get_init_apitype(CpuContext* ctx) { ctx->r[2] = g_state.init_apitype; }
void set_init_key_config(CpuContext* ctx) { ctx->r[2] = std::exchange(g_state.init_key_config, ctx->r[4]); }
void get_init_key_config(CpuContext* ctx) { ctx->r[2] = g_state.init_key_config; }
void set_init_filename(CpuContext* ctx) {
    if (!ctx->r[4]) { ctx->r[2] = kFailed; return; }
    g_state.init_filename = ctx->r[4];
    ctx->r[2] = 0;
}
/// kuKernelInitFileName(char* out)
void get_init_filename(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = kFailed; return; }
    const std::string path = g_state.init_filename ? ctx->mem->read_cstr(g_state.init_filename) : std::string();
    ctx->mem->write_block(ctx->r[4], path.c_str(), path.size() + 1);
    ctx->r[2] = 0;
}
/// The boot device follows from the API type: 0x40 is the memory stick.
void boot_from(CpuContext* ctx) { ctx->r[2] = (g_state.init_apitype & 0xF0u) == 0x40u ? 0x40u : 0x20u; }

void sctrl_rand(CpuContext* ctx) {
    static std::mt19937 generator{std::random_device{}()};
    ctx->r[2] = generator();
}
void set_speed(CpuContext* ctx) {
    const uint32_t cpu = ctx->r[4], bus = ctx->r[5];
    call_by_name(ctx, "scePower", "scePowerSetClockFrequency", {cpu, cpu, bus});
}
/// All VSH load variants replace the running program with (file, param).
void load_exec(CpuContext* ctx) { call_by_name(ctx, "LoadExecForUser", "sceKernelLoadExec", {ctx->r[4], ctx->r[5]}); }
void load_exec_apitype(CpuContext* ctx) { call_by_name(ctx, "LoadExecForUser", "sceKernelLoadExec", {ctx->r[5], ctx->r[6]}); }

void get_thread_by_name(CpuContext* ctx) {
    ctx->r[2] = kFailed;
    if (!ctx->mem || !ctx->r[4]) return;
    const uint32_t id = find_thread_by_name(ctx->mem->read_cstr(ctx->r[4], 64));
    if (id != 0) ctx->r[2] = id;
}

// --- KUBridge: kernel access for user programs ------------------------------------

void ku_peek(CpuContext* ctx) {
    // Kernel and hardware addresses are not modeled; they read as zero.
    try { ctx->r[2] = ctx->mem ? ctx->mem->read_u32(ctx->r[4]) : 0; }
    catch (const MemoryAccessError&) { ctx->r[2] = 0; }
}
void ku_poke(CpuContext* ctx) {
    try { if (ctx->mem) ctx->mem->write_u32(ctx->r[4], ctx->r[5]); }
    catch (const MemoryAccessError&) { return; }
}
void ku_memcpy(CpuContext* ctx) {
    const uint32_t dest = ctx->r[4], src = ctx->r[5], size = ctx->r[6];
    ctx->r[2] = dest;
    if (!ctx->mem || !size) return;
    try { std::memmove(ctx->mem->host_ptr(dest, size), ctx->mem->host_ptr(src, size), size); }
    catch (const MemoryAccessError&) { return; }
}
/// struct { u32 args[12]; u32 ret1, ret2; }
void ku_call(CpuContext* ctx) {
    const uint32_t func = ctx->r[4], block = ctx->r[5];
    if (!ctx->mem || !func || (func & 3u) || !block) { ctx->r[2] = kFailed; return; }
    std::array<uint32_t, 12> args{};
    for (uint32_t i = 0; i < args.size(); ++i) args[i] = ctx->mem->read_u32(block + i * 4);
    const auto [low, high] = call_guest_function(ctx, func, args);
    ctx->mem->write_u32(block + 48, low);
    ctx->mem->write_u32(block + 52, high);
    ctx->r[2] = 0;
}
void ku_load_module(CpuContext* ctx) {
    call_by_name(ctx, "ModuleMgrForUser", "sceKernelLoadModule", {ctx->r[4], ctx->r[5], ctx->r[6]});
}
void ku_load_module_apitype(CpuContext* ctx) {
    call_by_name(ctx, "ModuleMgrForUser", "sceKernelLoadModule", {ctx->r[5], ctx->r[6], ctx->r[7]});
}

/// Libraries that exist only as names so far.
void not_implemented(CpuContext* ctx) { ctx->r[2] = 0x8002013Au; }

} // namespace

void register_sce_custom_firmware(nid::NidRegistry& reg) {
    // C library exported to user modules
    reg.register_firmware_variants("SysclibForUser", "__udivdi3", "SysclibForKernel", 0x7DEE14DEu, {0x7DEE14DEu});
    reg.register_firmware_variants("SysclibForUser", "__udivmoddi4", "SysclibForKernel", 0xDF17F4A2u, {0xDF17F4A2u});
    reg.register_firmware_variants("SysclibForUser", "__umoddi3", "SysclibForKernel", 0x5E8E5F42u, {0x5E8E5F42u});
    reg.register_handler("SysclibForUser", 0x1D83F344u, "atob", &cfw_atob);
    reg.register_firmware_variants("SysclibForUser", "bcmp", "SysclibForKernel", 0x7F8A6F23u, {0x7F8A6F23u});
    reg.register_firmware_variants("SysclibForUser", "bcopy", "SysclibForKernel", 0x097049BDu, {0x097049BDu});
    reg.register_firmware_variants("SysclibForUser", "bzero", "SysclibForKernel", 0x86FEFCE9u, {0x86FEFCE9u});
    reg.register_firmware_variants("SysclibForUser", "memchr", "SysclibForKernel", 0x68A78817u, {0x68A78817u});
    reg.register_firmware_variants("SysclibForUser", "memcmp", "SysclibForKernel", 0x81D0D1F7u, {0x81D0D1F7u});
    reg.register_firmware_variants("SysclibForUser", "memcpy", "SysclibForKernel", 0xAB7592FFu, {0xAB7592FFu});
    reg.register_firmware_variants("SysclibForUser", "memmove", "SysclibForKernel", 0xA48D2592u, {0xA48D2592u});
    reg.register_firmware_variants("SysclibForUser", "memset", "SysclibForKernel", 0x10F3BB61u, {0x10F3BB61u});
    reg.register_handler("SysclibForUser", 0xA65E8BC4u, "oe_free", &cfw_free);
    reg.register_handler("SysclibForUser", 0x12BC667Fu, "oe_free", &cfw_free);
    reg.register_firmware_variants("SysclibForUser", "snprintf", "SysclibForKernel", 0xC2145E80u, {0xC2145E80u});
    reg.register_firmware_variants("SysclibForUser", "sprintf", "SysclibForKernel", 0x7661E728u, {0x7661E728u});
    reg.register_firmware_variants("SysclibForUser", "strcasecmp", "scePaf", 0xED2B47FAu, {0xBC7554DFu});
    reg.register_firmware_variants("SysclibForUser", "strcat", "SysclibForKernel", 0x476FD94Au, {0x476FD94Au});
    reg.register_firmware_variants("SysclibForUser", "strchr", "SysclibForKernel", 0xB1DC2AE8u, {0xB1DC2AE8u});
    reg.register_firmware_variants("SysclibForUser", "strcmp", "SysclibForKernel", 0xC0AB8932u, {0xC0AB8932u});
    reg.register_firmware_variants("SysclibForUser", "strcpy", "SysclibForKernel", 0xEC6F1CF2u, {0xEC6F1CF2u});
    reg.register_firmware_variants("SysclibForUser", "strcspn", "SysclibForKernel", 0x89B79CB1u, {0x89B79CB1u});
    reg.register_firmware_variants("SysclibForUser", "strlen", "SysclibForKernel", 0x52DF196Cu, {0x52DF196Cu});
    reg.register_firmware_variants("SysclibForUser", "strncasecmp", "scePaf", 0x170E91BEu, {0xAC7554DFu});
    reg.register_firmware_variants("SysclibForUser", "strncat", "SysclibForKernel", 0xD3D1A3B9u, {0xD3D1A3B9u});
    reg.register_firmware_variants("SysclibForUser", "strncmp", "SysclibForKernel", 0x7AB35214u, {0x7AB35214u});
    reg.register_firmware_variants("SysclibForUser", "strncpy", "SysclibForKernel", 0xB49A7697u, {0xB49A7697u});
    reg.register_firmware_variants("SysclibForUser", "strnlen", "SysclibForKernel", 0x90C5573Du, {0x90C5573Du});
    reg.register_firmware_variants("SysclibForUser", "strpbrk", "SysclibForKernel", 0x0DFB7B6Cu, {0x0DFB7B6Cu});
    reg.register_firmware_variants("SysclibForUser", "strrchr", "SysclibForKernel", 0x4C0E0274u, {0x4C0E0274u});
    reg.register_firmware_variants("SysclibForUser", "strspn", "SysclibForKernel", 0x62AE052Fu, {0x62AE052Fu});
    reg.register_firmware_variants("SysclibForUser", "strstr", "SysclibForKernel", 0x0D188658u, {0x0D188658u});
    reg.register_firmware_variants("SysclibForUser", "strtok_r", "SysclibForKernel", 0x1AB53A58u, {0x1AB53A58u});
    reg.register_firmware_variants("SysclibForUser", "strtoul", "SysclibForKernel", 0x6A7900E1u, {0x6A7900E1u});
    reg.register_firmware_variants("SysclibForUser", "tolower", "SysclibForKernel", 0x3EC5BBF6u, {0x3EC5BBF6u});
    reg.register_firmware_variants("SysclibForUser", "toupper", "SysclibForKernel", 0xCE2F7487u, {0xCE2F7487u});
    reg.register_handler("SysclibForUser", 0x4C0FE24Cu, "user_malloc", &cfw_malloc);
    reg.register_handler("SysclibForUser", 0xB19C939Au, "user_memalign", &cfw_memalign);
    reg.register_firmware_variants("SysclibForUser", "wmemset", "SysclibForKernel", 0x1493EBD9u, {0x1493EBD9u});
    reg.register_firmware_variants("SysclibForUser", "ownstrtol", "SysclibForKernel", 0x47DD934Du, {0x47DD934Du});
    // SystemCtrlForUser
    for (const char* library : {"SystemCtrlForUser", "SystemCtrlForKernel"}) {
        reg.register_handler(library, 0xB00B1E55u, "sctrlArkGetConfig", &get_ark_config);
        reg.register_handler(library, 0x17691875u, "sctrlFlushCache", &sceKernelIcacheInvalidateAll);
        reg.register_handler(library, 0xDB39A3ECu, "sctrlHENHijackFunction", &hijack_function);
        reg.register_handler(library, 0x159AF5CCu, "sctrlHENFindFunction", &find_function);
    }
    reg.register_handler("SystemCtrlForKernel", 0xD67E7551u, "sctrlSEGetConfigInternal", &get_se_config_internal);
    reg.register_handler("ArkCtrl", 0xB00B1E55u, "sctrlArkGetConfig", &get_ark_config);
    reg.register_handler("ArkCtrl", 0x6EAFC03Du, "sctrlArkSetConfig", &set_ark_config);
    reg.register_handler("SystemCtrlForUser", 0x23833651u, "sctrlGetThreadUIDByName", &get_thread_by_name);
    reg.register_handler("SystemCtrlForUser", 0x16100529u, "LZ4_decompress_fast", &lz4_decompress);
    reg.register_handler("SystemCtrlForUser", 0x98012538u, "SetSpeed", &set_speed);
    reg.register_handler("SystemCtrlForUser", 0xF462EE55u, "sctrlDeflateDecompress", &sctrl_deflate);
    reg.register_handler("SystemCtrlForUser", 0x5D665044u, "sctrlGzipDecompress", &sctrl_gzip);
    reg.register_handler("SystemCtrlForUser", 0xCC9ADCF8u, "sctrlHENSetSpeed", &set_speed);
    reg.register_handler("SystemCtrlForUser", 0x1C90BECBu, "sctrlHENSetStartModuleHandler", &set_start_module_handler);
    reg.register_handler("SystemCtrlForUser", 0x053FAC1Du, "sctrlKernelBootFrom", &boot_from);
    reg.register_handler("SystemCtrlForUser", 0x577AF198u, "sctrlKernelLoadExecVSHDisc", &load_exec);
    reg.register_handler("SystemCtrlForUser", 0x94FE5E4Bu, "sctrlKernelLoadExecVSHDiscUpdater", &load_exec);
    reg.register_handler("SystemCtrlForUser", 0xAF22D576u, "sctrlKernelLoadExecVSHEf2", &load_exec);
    reg.register_handler("SystemCtrlForUser", 0x75643FCAu, "sctrlKernelLoadExecVSHMs1", &load_exec);
    reg.register_handler("SystemCtrlForUser", 0xABA7F1B0u, "sctrlKernelLoadExecVSHMs2", &load_exec);
    reg.register_handler("SystemCtrlForUser", 0x7B369596u, "sctrlKernelLoadExecVSHMs3", &load_exec);
    reg.register_handler("SystemCtrlForUser", 0xD690750Fu, "sctrlKernelLoadExecVSHMs4", &load_exec);
    reg.register_handler("SystemCtrlForUser", 0x2D10FB28u, "sctrlKernelLoadExecVSHWithApitype", &load_exec_apitype);
    reg.register_handler("SystemCtrlForUser", 0xB364FBB4u, "sctrlKernelRand", &sctrl_rand);
    reg.register_handler("SystemCtrlForUser", 0xD8FF9B99u, "sctrlKernelSetDevkitVersion", &set_devkit_version);
    reg.register_handler("SystemCtrlForUser", 0x8D5BE1F0u, "sctrlKernelSetInitApitype", &set_init_apitype);
    reg.register_handler("SystemCtrlForUser", 0x128112C3u, "sctrlKernelSetInitFileName", &set_init_filename);
    reg.register_handler("SystemCtrlForUser", 0xCB76B778u, "sctrlKernelSetInitKeyConfig", &set_init_key_config);
    reg.register_handler("SystemCtrlForUser", 0xB551220Cu, "sctrlKernelSetInitKeyConfig", &set_init_key_config);
    reg.register_handler("SystemCtrlForUser", 0xEB74FE45u, "sctrlKernelSetUserLevel", &set_user_level);
    reg.register_handler("SystemCtrlForUser", 0x70B92B45u, "sctrlSEGetBootConfFileIndex", &get_boot_index);
    reg.register_handler("SystemCtrlForUser", 0x16C3B7EEu, "sctrlSEGetConfig", &get_se_config);
    reg.register_handler("SystemCtrlForUser", 0xABEF849Bu, "sctrlSEGetDiscType", &get_disc_type);
    reg.register_handler("SystemCtrlForUser", 0xBC939DC1u, "sctrlSESetBootConfFileIndex", &set_boot_index);
    reg.register_handler("SystemCtrlForUser", 0x5CB025F0u, "sctrlSESetBootConfFileIndex", &set_boot_index);
    reg.register_handler("SystemCtrlForUser", 0x1DDDAD0Cu, "sctrlSESetConfig", &set_se_config);
    reg.register_handler("SystemCtrlForUser", 0x31C6160Du, "sctrlSESetDiscType", &set_disc_type);
    reg.register_handler("SystemCtrlForUser", 0x5A35C948u, "sctrlSESetUmdFile", &set_umd_file);
    reg.register_handler("SystemCtrlForUser", 0xB64186D0u, "sctrlSESetUmdFile", &set_umd_file);
    // SystemCtrlForKernel
    reg.register_handler("SystemCtrlForKernel", 0x23833651u, "sctrlGetThreadUIDByName", &get_thread_by_name);
    reg.register_handler("SystemCtrlForKernel", 0x16100529u, "LZ4_decompress_fast", &lz4_decompress);
    reg.register_handler("SystemCtrlForKernel", 0x98012538u, "SetSpeed", &set_speed);
    reg.register_handler("SystemCtrlForKernel", 0xA65E8BC4u, "oe_free", &cfw_free);
    reg.register_handler("SystemCtrlForKernel", 0xF9584CADu, "oe_malloc", &cfw_malloc);
    reg.register_handler("SystemCtrlForKernel", 0xCC9ADCF8u, "sctrlHENSetSpeed", &set_speed);
    reg.register_handler("SystemCtrlForKernel", 0x1C90BECBu, "sctrlHENSetStartModuleHandler", &set_start_module_handler);
    reg.register_handler("SystemCtrlForKernel", 0x053FAC1Du, "sctrlKernelBootFrom", &boot_from);
    reg.register_handler("SystemCtrlForKernel", 0x577AF198u, "sctrlKernelLoadExecVSHDisc", &load_exec);
    reg.register_handler("SystemCtrlForKernel", 0x94FE5E4Bu, "sctrlKernelLoadExecVSHDiscUpdater", &load_exec);
    reg.register_handler("SystemCtrlForKernel", 0xAF22D576u, "sctrlKernelLoadExecVSHEf2", &load_exec);
    reg.register_handler("SystemCtrlForKernel", 0x75643FCAu, "sctrlKernelLoadExecVSHMs1", &load_exec);
    reg.register_handler("SystemCtrlForKernel", 0xABA7F1B0u, "sctrlKernelLoadExecVSHMs2", &load_exec);
    reg.register_handler("SystemCtrlForKernel", 0x7B369596u, "sctrlKernelLoadExecVSHMs3", &load_exec);
    reg.register_handler("SystemCtrlForKernel", 0xD690750Fu, "sctrlKernelLoadExecVSHMs4", &load_exec);
    reg.register_handler("SystemCtrlForKernel", 0x2D10FB28u, "sctrlKernelLoadExecVSHWithApitype", &load_exec_apitype);
    reg.register_handler("SystemCtrlForKernel", 0xB364FBB4u, "sctrlKernelRand", &sctrl_rand);
    reg.register_handler("SystemCtrlForKernel", 0xD8FF9B99u, "sctrlKernelSetDevkitVersion", &set_devkit_version);
    reg.register_handler("SystemCtrlForKernel", 0x8D5BE1F0u, "sctrlKernelSetInitApitype", &set_init_apitype);
    reg.register_handler("SystemCtrlForKernel", 0x128112C3u, "sctrlKernelSetInitFileName", &set_init_filename);
    reg.register_handler("SystemCtrlForKernel", 0xCB76B778u, "sctrlKernelSetInitKeyConfig", &set_init_key_config);
    reg.register_handler("SystemCtrlForKernel", 0xB551220Cu, "sctrlKernelSetInitKeyConfig", &set_init_key_config);
    reg.register_handler("SystemCtrlForKernel", 0xEB74FE45u, "sctrlKernelSetUserLevel", &set_user_level);
    reg.register_handler("SystemCtrlForKernel", 0x70B92B45u, "sctrlSEGetBootConfFileIndex", &get_boot_index);
    reg.register_handler("SystemCtrlForKernel", 0x16C3B7EEu, "sctrlSEGetConfig", &get_se_config);
    reg.register_handler("SystemCtrlForKernel", 0xABEF849Bu, "sctrlSEGetDiscType", &get_disc_type);
    reg.register_handler("SystemCtrlForKernel", 0xBA21998Eu, "sctrlSEGetUmdFile", &get_umd_file);
    reg.register_handler("SystemCtrlForKernel", 0xBC939DC1u, "sctrlSESetBootConfFileIndex", &set_boot_index);
    reg.register_handler("SystemCtrlForKernel", 0x5CB025F0u, "sctrlSESetBootConfFileIndex", &set_boot_index);
    reg.register_handler("SystemCtrlForKernel", 0x1DDDAD0Cu, "sctrlSESetConfig", &set_se_config);
    reg.register_handler("SystemCtrlForKernel", 0x31C6160Du, "sctrlSESetDiscType", &set_disc_type);
    reg.register_handler("SystemCtrlForKernel", 0x5A35C948u, "sctrlSESetUmdFile", &set_umd_file);
    reg.register_handler("SystemCtrlForKernel", 0x221400A6u, "sctrlSetStartModuleExtra", &set_start_module_extra);
    // KUBridge
    reg.register_handler("KUBridge", 0x60DDB4AEu, "kuKernelBootFrom", &boot_from);
    reg.register_handler("KUBridge", 0x9060F69Du, "kuKernelCall", &ku_call);
    reg.register_handler("KUBridge", 0x5C6C3DBAu, "kuKernelCallExtendStack", &ku_call);
    reg.register_handler("KUBridge", 0xD0D05A5Bu, "kuKernelGetUmdFile", &ku_get_umd_file);
    reg.register_handler("KUBridge", 0xA2ABB6D3u, "kuKernelGetUserLevel", &get_user_level);
    reg.register_handler("KUBridge", 0x8E5A4057u, "kuKernelInitApitype", &get_init_apitype);
    reg.register_handler("KUBridge", 0x1742445Fu, "kuKernelInitFileName", &get_init_filename);
    reg.register_handler("KUBridge", 0xB0B8824Eu, "kuKernelInitKeyConfig", &get_init_key_config);
    reg.register_handler("KUBridge", 0x4B321167u, "kuKernelFindModuleByName", &kuKernelFindModuleByName);
    reg.register_handler("KUBridge", 0x4C25EA72u, "kuKernelLoadModule", &ku_load_module);
    reg.register_handler("KUBridge", 0x1E9F0498u, "kuKernelLoadModuleWithApitype2", &ku_load_module_apitype);
    reg.register_handler("KUBridge", 0x6B4B577Fu, "kuKernelMemcpy", &ku_memcpy);
    reg.register_handler("KUBridge", 0x7A50075Eu, "kuKernelPeekw", &ku_peek);
    reg.register_handler("KUBridge", 0x0E73A39Du, "kuKernelPokew", &ku_poke);
    reg.register_handler("SystemCtrlForUser", 0xBA21998Eu, "sctrlSEGetUmdFile", &get_umd_file);
}

void register_sce_custom_firmware_names(nid::NidRegistry& reg) {
    reg.register_handler("SysclibForUser", 0x983B00FBu, "lowerString", &not_implemented, false);
    reg.register_handler("SysclibForUser", 0x87F8D2DAu, "ownstrtok", &not_implemented, false);
    reg.register_handler("SysclibForUser", 0xEFB593C9u, "strncat_s", &not_implemented, false);
    reg.register_handler("SysclibForUser", 0x5ABF13F5u, "strncpy_s", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x9947E189u, "FindProc", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x76C382FFu, "lzo1x_decompress", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x8476E2F1u, "sctrlArkExitLauncher", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x79553CCEu, "sctrlExitGameMenu", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x162DC9FCu, "sctrlExitToLauncher", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x99C088A5u, "sctrlExitToRecovery", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x9EFDE773u, "sctrlFindImportByNID", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xFAC22931u, "sctrlFindImportLib", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xFCE44FB8u, "sctrlGetInitPARAM", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x17E778E8u, "sctrlGetRealEthernetAddress", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x0796385Fu, "sctrlGetSfoPARAM", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x05D8E209u, "sctrlGetUsbState", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x8B2D99E4u, "sctrlHENApplyMemory", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xDA05C1E5u, "sctrlHENFakeDevkitVersion", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x2E2935EFu, "sctrlHENIsDevhook", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xD339E2E9u, "sctrlHENIsSE", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xCE0A654Eu, "sctrlHENLoadModuleOnReboot", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x826668E9u, "sctrlHENPatchSyscall", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x02BFCB5Fu, "sctrlHENPatchSyscall", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x646FE67Fu, "sctrlHENSetLoadRebootOverrideHandler", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x745286D1u, "sctrlHENSetMemory", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xDCDC3891u, "sctrlHENSetRebootexOverride", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xE918D837u, "sctrlHENSetTestingTool", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xAD9849FEu, "sctrlKernelMsIsEf", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x32677DD3u, "sctrlKernelResolveNid", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x603EE1D0u, "sctrlKernelSetNidResolver", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x2BA770CDu, "sctrlKernelSetUMDEmuFile", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x2A868045u, "sctrlModuleTextAddr", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x287C1E4Fu, "sctrlPatchExitGame", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x62CAC4CFu, "sctrlPatchModule", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x053172F8u, "sctrlRebootDevice", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x8E426F09u, "sctrlSEGetConfigEx", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x85B520C6u, "sctrlSEMountUmdFromFile", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xAD4D5EA5u, "sctrlSESetConfigEx", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0xFFEFA034u, "sctrlSESetDiscOut", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x512E0CD8u, "sctrlSEUmountUmd", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x80C0ED7Bu, "sctrlStartUsb", &not_implemented, false);
    reg.register_handler("SystemCtrlForUser", 0x5FC12767u, "sctrlStopUsb", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xB86E36D1u, "ApplyMemory", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x9947E189u, "FindProc", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xAC56B90Bu, "GetUmdFile", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xB64186D0u, "SetUmdFile", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x1E5436EEu, "oe_mallocinit", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xE34A0D97u, "oe_mallocterminate", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x8476E2F1u, "sctrlArkExitLauncher", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x79553CCEu, "sctrlExitGameMenu", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x162DC9FCu, "sctrlExitToLauncher", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x99C088A5u, "sctrlExitToRecovery", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x9EFDE773u, "sctrlFindImportByNID", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xFAC22931u, "sctrlFindImportLib", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xFCE44FB8u, "sctrlGetInitPARAM", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x557F0B8Cu, "sctrlGetInitTextAddr", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x72F29A6Eu, "sctrlGetInitTextAddr", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x17E778E8u, "sctrlGetRealEthernetAddress", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x0796385Fu, "sctrlGetSfoPARAM", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x7021205Fu, "sctrlGetTitleid", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x05D8E209u, "sctrlGetUsbState", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x8B2D99E4u, "sctrlHENApplyMemory", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x39DF1C8Bu, "sctrlHENFindImport", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xE6B0F656u, "sctrlHENFindImport", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x2E2935EFu, "sctrlHENIsDevhook", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xD339E2E9u, "sctrlHENIsSE", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xCE0A654Eu, "sctrlHENLoadModuleOnReboot", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x826668E9u, "sctrlHENPatchSyscall", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x02BFCB5Fu, "sctrlHENPatchSyscall", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x07232EA5u, "sctrlHENRegisterHomebrewLoader", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xAC0E84D1u, "sctrlHENRegisterKDecryptHandler", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x6A5F76B5u, "sctrlHENRegisterLLEHandler", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x1F3037FBu, "sctrlHENRegisterMDecryptHandler", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x646FE67Fu, "sctrlHENSetLoadRebootOverrideHandler", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x745286D1u, "sctrlHENSetMemory", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xDCDC3891u, "sctrlHENSetRebootexOverride", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xAD9849FEu, "sctrlKernelMsIsEf", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x32677DD3u, "sctrlKernelResolveNid", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x603EE1D0u, "sctrlKernelSetNidResolver", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x2BA770CDu, "sctrlKernelSetUMDEmuFile", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x2A868045u, "sctrlModuleTextAddr", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x287C1E4Fu, "sctrlPatchExitGame", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x62CAC4CFu, "sctrlPatchModule", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x053172F8u, "sctrlRebootDevice", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x2F157BAFu, "sctrlSEApplyConfig", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x8E426F09u, "sctrlSEGetConfigEx", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xBBF21F64u, "sctrlSEGetUmdFileEx", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x85B520C6u, "sctrlSEMountUmdFromFile", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xAD4D5EA5u, "sctrlSESetConfigEx", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xFFEFA034u, "sctrlSESetDiscOut", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0xCF817542u, "sctrlSESetUmdFileEx", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x512E0CD8u, "sctrlSEUmountUmd", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x259B51CEu, "sctrlSetCustomStartModule", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x80C0ED7Bu, "sctrlStartUsb", &not_implemented, false);
    reg.register_handler("SystemCtrlForKernel", 0x5FC12767u, "sctrlStopUsb", &not_implemented, false);
    reg.register_handler("KUBridge", 0xCC5F0398u, "kuKernelFindModuleByAddress", &not_implemented, false);
    reg.register_handler("KUBridge", 0x219DE4D2u, "kuKernelIcacheInvalidateAll", &sceKernelIcacheInvalidateAll, true);
    reg.register_handler("KUBridge", 0x501E983Du, "kuKernelInitMode", &not_implemented, false);
    reg.register_handler("KUBridge", 0xC4AF12ABu, "kuKernelSetDdrMemoryProtection", &not_implemented, false);
    reg.register_handler("ARKdebug", 0xC5BB760Fu, "PRTSTR11", &not_implemented, false);
    reg.register_handler("ARKdebug", 0x7438ADD0u, "colorDebug", &not_implemented, false);
    reg.register_handler("ARKdebug", 0x5F005E45u, "dumpJAL", &not_implemented, false);
    reg.register_handler("ARKdebug", 0x039DFB67u, "initScreen", &not_implemented, false);
    reg.register_handler("ARKdebug", 0x68363B69u, "installJALTrace", &not_implemented, false);
    reg.register_handler("ARKdebug", 0xBB365B42u, "installMemoryJALTrace", &not_implemented, false);
    reg.register_handler("ARKdebug", 0x804572A3u, "installModuleJALTrace", &not_implemented, false);
    reg.register_handler("ARKdebug", 0x3DF7F7D8u, "printk", &not_implemented, false);
    reg.register_handler("ARKdebug", 0xCB739F42u, "printkCached", &not_implemented, false);
    reg.register_handler("ARKdebug", 0x5C94CB48u, "printkSync", &not_implemented, false);
    reg.register_handler("AdrenalineCtrl", 0x05D8E209u, "sctrlGetUsbState", &not_implemented, false);
    reg.register_handler("AdrenalineCtrl", 0x80C0ED7Bu, "sctrlStartUsb", &not_implemented, false);
    reg.register_handler("AdrenalineCtrl", 0x5FC12767u, "sctrlStopUsb", &not_implemented, false);
    reg.register_handler("BlueScreenOfDeathLib", 0xCDA22F1Bu, "BlueScreenOfDeathHandler", &not_implemented, false);
    reg.register_handler("BlueScreenOfDeathLib", 0x245B0ED2u, "BlueScreenOfDeathRegister", &not_implemented, false);
    reg.register_handler("CacheCtrl", 0xC0736FD6u, "infernoCacheSetPolicy", &not_implemented, false);
    reg.register_handler("CacheCtrl", 0x5CC24481u, "isocache_stat", &not_implemented, false);
    reg.register_handler("DcManager", 0x4914B8D1u, "LW", &not_implemented, false);
    reg.register_handler("DcManager", 0x109A36FCu, "SW", &not_implemented, false);
    reg.register_handler("DcManager", 0x7E9128B0u, "dcEraseNandBlock", &not_implemented, false);
    reg.register_handler("DcManager", 0x9C87A1C7u, "dcGetCancelMode", &not_implemented, false);
    reg.register_handler("DcManager", 0xA22190CEu, "dcGetHardwareInfo", &not_implemented, false);
    reg.register_handler("DcManager", 0x741FFCFDu, "dcGetNandInfo", &not_implemented, false);
    reg.register_handler("DcManager", 0xE5F8523Du, "dcIdStorageCreateAtomicLeaves", &not_implemented, false);
    reg.register_handler("DcManager", 0xFFAAC913u, "dcIdStorageCreateLeaf", &not_implemented, false);
    reg.register_handler("DcManager", 0x34F3F7FCu, "dcIdStorageFlush", &not_implemented, false);
    reg.register_handler("DcManager", 0xFE8EA2A0u, "dcIdStorageFormat", &not_implemented, false);
    reg.register_handler("DcManager", 0x127323A6u, "dcIdStorageReadLeaf", &not_implemented, false);
    reg.register_handler("DcManager", 0x767A728Eu, "dcIdStorageUnformat", &not_implemented, false);
    reg.register_handler("DcManager", 0x549329DFu, "dcIdStorageWriteLeaf", &not_implemented, false);
    reg.register_handler("DcManager", 0x3534B9C1u, "dcKirkCmd", &not_implemented, false);
    reg.register_handler("DcManager", 0xA899D713u, "dcLflashStartFDisk", &not_implemented, false);
    reg.register_handler("DcManager", 0x39D91E83u, "dcLflashStartFatfmt", &not_implemented, false);
    reg.register_handler("DcManager", 0xEA3F4DE5u, "dcLockNand", &not_implemented, false);
    reg.register_handler("DcManager", 0x3A3EA355u, "dcPatchModule", &not_implemented, false);
    reg.register_handler("DcManager", 0xD298BA53u, "dcPatchModuleString", &not_implemented, false);
    reg.register_handler("DcManager", 0x48DDEA84u, "dcQueryRealMacAddress", &not_implemented, false);
    reg.register_handler("DcManager", 0x7EB5614Au, "dcReadNandBlock", &not_implemented, false);
    reg.register_handler("DcManager", 0xAD3509E5u, "dcRegisterPhysicalFormatCallback", &not_implemented, false);
    reg.register_handler("DcManager", 0xF5161120u, "dcSetCancelMode", &not_implemented, false);
    reg.register_handler("DcManager", 0xA6C4148Au, "dcSysconReceiveSetParam", &not_implemented, false);
    reg.register_handler("DcManager", 0x4A5FCC2Fu, "dcUnlockNand", &not_implemented, false);
    reg.register_handler("DcManager", 0x1A718513u, "dcUnregisterPhysicalFormatCallback", &not_implemented, false);
    reg.register_handler("DcManager", 0x504C82B4u, "dcWriteNandBlock", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x7E9128B0u, "dcEraseNandBlock", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x9C87A1C7u, "dcGetCancelMode", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0xA22190CEu, "dcGetHardwareInfo", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x741FFCFDu, "dcGetNandInfo", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0xA899D713u, "dcLflashStartFDisk", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x39D91E83u, "dcLflashStartFatfmt", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0xEA3F4DE5u, "dcLockNand", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x3A3EA355u, "dcPatchModule", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0xD298BA53u, "dcPatchModuleString", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x48DDEA84u, "dcQueryRealMacAddress", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x7EB5614Au, "dcReadNandBlock", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0xAD3509E5u, "dcRegisterPhysicalFormatCallback", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0xF5161120u, "dcSetCancelMode", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x4A5FCC2Fu, "dcUnlockNand", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x1A718513u, "dcUnregisterPhysicalFormatCallback", &not_implemented, false);
    reg.register_handler("DcManager_driver", 0x504C82B4u, "dcWriteNandBlock", &not_implemented, false);
    reg.register_handler("FlashEmu", 0xD780E25Cu, "InstallFlashEmu", &not_implemented, false);
    reg.register_handler("FlashEmu", 0xDE3E3022u, "UninstallFlashEmu", &not_implemented, false);
    reg.register_handler("KModule", 0xEDE4C954u, "get_kirk_header", &not_implemented, false);
    reg.register_handler("PSPCompat", 0x2EE76C36u, "sctrlArkReplaceUmdKeys", &not_implemented, false);
    reg.register_handler("Plutonium", 0xE4BAB456u, "PlutoniumColdReset", &not_implemented, false);
    reg.register_handler("Plutonium", 0x340AC1E4u, "PlutoniumGetModel", &not_implemented, false);
    reg.register_handler("Plutonium", 0x7E91802Au, "PlutoniumLoadUranium", &not_implemented, false);
    reg.register_handler("Plutonium", 0x791E6046u, "PlutoniumStartUpdater", &not_implemented, false);
    reg.register_handler("PopcornPrivate", 0x6F2B3898u, "decompressData", &not_implemented, false);
    reg.register_handler("PopcornPrivate", 0xC7C40161u, "decompress_data", &not_implemented, false);
    reg.register_handler("PopcornPrivate", 0x781E0C8Fu, "myCtrlPeekBufferNegative", &not_implemented, false);
    reg.register_handler("PopcornPrivate", 0x23CA99FBu, "myCtrlPeekBufferPositive", &not_implemented, false);
    reg.register_handler("PopcornPrivate", 0xEDDA97E8u, "myCtrlReadBufferNegative", &not_implemented, false);
    reg.register_handler("PopcornPrivate", 0x78115CF4u, "myCtrlReadBufferPositive", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0x73C9DA17u, "isLoadingPlugins", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0x272984FDu, "isSystemBooted", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0x657301D9u, "msstorCacheDisable", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0x5D7817CFu, "msstorCacheInit", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0xFFC9D099u, "msstorCacheStat", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0xC0E151D0u, "msstor_disable_cache", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0xD3014719u, "msstor_stat", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0x6EAFC03Du, "sctrlArkSetConfig", &set_ark_config);
    reg.register_handler("SystemCtrlPrivate", 0x77E68D5Fu, "sctrlHENSetPluginHandler", &not_implemented, false);
    reg.register_handler("SystemCtrlPrivate", 0xCBF8948Du, "sctrlHENSetRebootexConfig", &not_implemented, false);
    reg.register_handler("USBHostFS", 0x89D91015u, "usbAsyncFlush", &not_implemented, false);
    reg.register_handler("USBHostFS", 0xBA9F1145u, "usbAsyncRead", &not_implemented, false);
    reg.register_handler("USBHostFS", 0xE4C00162u, "usbAsyncReadWithTimeout", &not_implemented, false);
    reg.register_handler("USBHostFS", 0x75246D41u, "usbAsyncRegister", &not_implemented, false);
    reg.register_handler("USBHostFS", 0x587DDEDAu, "usbAsyncUnregister", &not_implemented, false);
    reg.register_handler("USBHostFS", 0x5D1F19A0u, "usbAsyncWrite", &not_implemented, false);
    reg.register_handler("USBHostFS", 0x642EF71Eu, "usbLockBus", &not_implemented, false);
    reg.register_handler("USBHostFS", 0x439E6C6Cu, "usbUnlockBus", &not_implemented, false);
    reg.register_handler("USBHostFS", 0xFF18E862u, "usbWaitForConnect", &not_implemented, false);
    reg.register_handler("USBHostFS", 0x4ABA9C2Bu, "usbWriteBulkData", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0x89D91015u, "usbAsyncFlush", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0xBA9F1145u, "usbAsyncRead", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0xE4C00162u, "usbAsyncReadWithTimeout", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0x75246D41u, "usbAsyncRegister", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0x587DDEDAu, "usbAsyncUnregister", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0x5D1F19A0u, "usbAsyncWrite", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0x642EF71Eu, "usbLockBus", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0x439E6C6Cu, "usbUnlockBus", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0xFF18E862u, "usbWaitForConnect", &not_implemented, false);
    reg.register_handler("USBHostFS_driver", 0x4ABA9C2Bu, "usbWriteBulkData", &not_implemented, false);
    reg.register_handler("VitaPopsForKernel", 0x05682663u, "sctrlARKSetPSXVramHandler", &not_implemented, false);
    reg.register_handler("VitaPopsForUser", 0xD226D12Eu, "sceDisplayGetFrameBufPatched", &not_implemented, false);
    reg.register_handler("VitaPopsForUser", 0x796CAC37u, "sceKernelResumeThreadPatched", &not_implemented, false);
    reg.register_handler("VitaPopsForUser", 0xE94429D6u, "sceKernelSuspendThreadPatched", &not_implemented, false);
    reg.register_handler("VitaPopsForUser", 0x05682663u, "sctrlARKSetPSXVramHandler", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x12DC7CF4u, "fakeParamInexistance", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x29154CE0u, "has_prometheus_module", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x39F5F78Eu, "has_update_file", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x4DA81CDDu, "isoClose", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0xE2498CECu, "isoGetFileInfo", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x4BDA734Fu, "isoGetTotalSectorSize", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0xF1E6A46Du, "isoOpen", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0xC4B3078Eu, "isoRead", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x0B8D8F45u, "vctrlGetRegistryValue", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x3A65060Du, "vctrlSetRegistryValue", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0xCD6B3913u, "vctrlVSHExitVSHMenu", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0xFD26DA72u, "vctrlVSHRegisterVshMenu", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0xC1BE3884u, "vctrlVSHUpdateConfig", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0x36197FB3u, "vshCtrlDeleteHibernation", &not_implemented, false);
    reg.register_handler("VshCtrlLib", 0xC1FED158u, "vshDetectDiscType", &not_implemented, false);
    reg.register_handler("VshCtrlPrivate", 0x9F52027Bu, "GetUsbStatusPatched", &not_implemented, false);
    reg.register_handler("VshCtrlPrivate", 0xDD22E6D1u, "InitUsbPatched", &not_implemented, false);
    reg.register_handler("VshCtrlPrivate", 0x7AD3939Fu, "ShutdownUsbPatched", &not_implemented, false);
    reg.register_handler("VshCtrlPrivate", 0x1163CF81u, "sceUpdateDownloadSetVersionPatched", &not_implemented, false);
    reg.register_handler("guglue", 0x29631777u, "sceGuClutLoad", &not_implemented, false);
    reg.register_handler("guglue", 0x050A7EB0u, "sceGuClutMode", &not_implemented, false);
    reg.register_handler("guglue", 0x4B4F39FCu, "sceGuDisable", &not_implemented, false);
    reg.register_handler("guglue", 0x5071E27Au, "sceGuDrawArray", &not_implemented, false);
    reg.register_handler("guglue", 0x7E0EADDEu, "sceGuEnable", &not_implemented, false);
    reg.register_handler("guglue", 0xCCCC2EDCu, "sceGuGetMemory", &not_implemented, false);
    reg.register_handler("guglue", 0xB8730CB7u, "sceGuScissor", &not_implemented, false);
    reg.register_handler("guglue", 0xBDEA3115u, "sceGuTexEnvColor", &not_implemented, false);
    reg.register_handler("guglue", 0x3BA5C5CCu, "sceGuTexFilter", &not_implemented, false);
    reg.register_handler("guglue", 0x16AB1034u, "sceGuTexFunc", &not_implemented, false);
    reg.register_handler("guglue", 0x7E5AED26u, "sceGuTexImage", &not_implemented, false);
    reg.register_handler("guglue", 0x3A4D566Bu, "sceGuTexMode", &not_implemented, false);
    reg.register_handler("guglue", 0xB07562ABu, "sceGuTexOffset", &not_implemented, false);
    reg.register_handler("guglue", 0x8053C305u, "sceGuTexWrap", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xB79A6C46u, "idsRegenerationCreateCertificatesAndUMDKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0x4E95D36Fu, "idsRegenerationGenerateCallibrationKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xFA2368E8u, "idsRegenerationGenerateFactoryFirmwareKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xC44FE956u, "idsRegenerationGetAudioVolumeSetupKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0x6015A7CDu, "idsRegenerationGetDefaultXMBColorKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xEE1AD992u, "idsRegenerationGetFactoryBadBlocksKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0x0B33639Au, "idsRegenerationGetHwConfigKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xFEE3C55Bu, "idsRegenerationGetIndex", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0x0EF8731Du, "idsRegenerationGetLCDKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0x8F7EE9C0u, "idsRegenerationGetMGKey40", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xFEA979A6u, "idsRegenerationGetMGKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xB417BCF0u, "idsRegenerationGetParentalLockKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0x87A30D3Au, "idsRegenerationGetSerialKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0x3F014928u, "idsRegenerationGetUnkKey140", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xB9156F27u, "idsRegenerationGetUnkKeys3X", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xD7603D82u, "idsRegenerationGetUnkKeys5253", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xBC42FEEDu, "idsRegenerationGetUsbKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xE37CC2E6u, "idsRegenerationGetWlanKey", &not_implemented, false);
    reg.register_handler("idsRegeneration", 0xBDE13E76u, "idsRegenerationSetup", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xB79A6C46u, "idsRegenerationCreateCertificatesAndUMDKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0x4E95D36Fu, "idsRegenerationGenerateCallibrationKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xFA2368E8u, "idsRegenerationGenerateFactoryFirmwareKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xC44FE956u, "idsRegenerationGetAudioVolumeSetupKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0x6015A7CDu, "idsRegenerationGetDefaultXMBColorKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xEE1AD992u, "idsRegenerationGetFactoryBadBlocksKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0x0B33639Au, "idsRegenerationGetHwConfigKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xFEE3C55Bu, "idsRegenerationGetIndex", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0x0EF8731Du, "idsRegenerationGetLCDKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0x8F7EE9C0u, "idsRegenerationGetMGKey40", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xFEA979A6u, "idsRegenerationGetMGKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xB417BCF0u, "idsRegenerationGetParentalLockKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0x87A30D3Au, "idsRegenerationGetSerialKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0x3F014928u, "idsRegenerationGetUnkKey140", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xB9156F27u, "idsRegenerationGetUnkKeys3X", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xD7603D82u, "idsRegenerationGetUnkKeys5253", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xBC42FEEDu, "idsRegenerationGetUsbKeys", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xE37CC2E6u, "idsRegenerationGetWlanKey", &not_implemented, false);
    reg.register_handler("idsRegeneration_driver", 0xBDE13E76u, "idsRegenerationSetup", &not_implemented, false);
    reg.register_handler("inferno_driver", 0x8CDE7F95u, "infernoCacheInit", &not_implemented, false);
    reg.register_handler("inferno_driver", 0xC0736FD6u, "infernoCacheSetPolicy", &not_implemented, false);
    reg.register_handler("inferno_driver", 0xCF8299BEu, "infernoSetDiscType", &not_implemented, false);
    reg.register_handler("inferno_driver", 0xB6522E93u, "infernoSetUmdDelay", &not_implemented, false);
    reg.register_handler("inferno_driver", 0xB573209Cu, "iso_read_with_stack", &not_implemented, false);
    reg.register_handler("intrafont", 0xE70425F0u, "intraFontActivate", &not_implemented, false);
    reg.register_handler("intrafont", 0x43222295u, "intraFontInit", &not_implemented, false);
    reg.register_handler("intrafont", 0xC1DDA431u, "intraFontLoad", &not_implemented, false);
    reg.register_handler("intrafont", 0x49542E71u, "intraFontLoadEx", &not_implemented, false);
    reg.register_handler("intrafont", 0xB67F0E98u, "intraFontMeasureText", &not_implemented, false);
    reg.register_handler("intrafont", 0xB4CC27B4u, "intraFontMeasureTextEx", &not_implemented, false);
    reg.register_handler("intrafont", 0x3933584Au, "intraFontMeasureTextUCS2", &not_implemented, false);
    reg.register_handler("intrafont", 0x3A172562u, "intraFontMeasureTextUCS2Ex", &not_implemented, false);
    reg.register_handler("intrafont", 0x73A00FD5u, "intraFontPrint", &not_implemented, false);
    reg.register_handler("intrafont", 0xBA1CEDD8u, "intraFontPrintColumn", &not_implemented, false);
    reg.register_handler("intrafont", 0x60B74159u, "intraFontPrintColumnEx", &not_implemented, false);
    reg.register_handler("intrafont", 0xE32D492Eu, "intraFontPrintColumnUCS2", &not_implemented, false);
    reg.register_handler("intrafont", 0xDF9C6F4Du, "intraFontPrintColumnUCS2Ex", &not_implemented, false);
    reg.register_handler("intrafont", 0xA623353Fu, "intraFontPrintEx", &not_implemented, false);
    reg.register_handler("intrafont", 0x208C3DFFu, "intraFontPrintUCS2", &not_implemented, false);
    reg.register_handler("intrafont", 0x2B027D36u, "intraFontPrintUCS2Ex", &not_implemented, false);
    reg.register_handler("intrafont", 0x2487F1B9u, "intraFontPrintf", &not_implemented, false);
    reg.register_handler("intrafont", 0x4280925Cu, "intraFontSetAltFont", &not_implemented, false);
    reg.register_handler("intrafont", 0x88EA2465u, "intraFontSetEncoding", &not_implemented, false);
    reg.register_handler("intrafont", 0x5E7343C2u, "intraFontSetStyle", &not_implemented, false);
    reg.register_handler("intrafont", 0x5490AF57u, "intraFontShutdown", &not_implemented, false);
    reg.register_handler("intrafont", 0xAAC3056Au, "intraFontUnload", &not_implemented, false);
    reg.register_handler("kbooti_update", 0x8B650F57u, "pspKbootiUpdateGetKbootiSize", &not_implemented, false);
    reg.register_handler("kbooti_update", 0x2FBA6BE4u, "pspKbootiUpdateKbooti", &not_implemented, false);
    reg.register_handler("kbooti_update", 0x32A8C95Au, "pspKbootiUpdateRestoreKbooti", &not_implemented, false);
    reg.register_handler("kpspident", 0xA27B1BA6u, "pspGetKirkVersion", &not_implemented, false);
    reg.register_handler("kpspident", 0xFF2702F2u, "pspGetSpockVersion", &not_implemented, false);
    reg.register_handler("kpspident", 0x7EC5A957u, "sceSysconGetBaryonVersion", &not_implemented, false);
    reg.register_handler("kpspident", 0xE7E87741u, "sceSysconGetPommelVersion", &not_implemented, false);
    reg.register_handler("kpspident", 0xE2A5D1EEu, "sceSysregGetTachyonVersion", &not_implemented, false);
    reg.register_handler("libpng", 0x9785BA9Au, "png_access_version_number", &not_implemented, false);
    reg.register_handler("libpng", 0xC0998546u, "png_chunk_warning", &not_implemented, false);
    reg.register_handler("libpng", 0x7AFD6B74u, "png_create_info_struct", &not_implemented, false);
    reg.register_handler("libpng", 0x6528115Du, "png_create_read_struct", &not_implemented, false);
    reg.register_handler("libpng", 0x4644B335u, "png_create_write_struct", &not_implemented, false);
    reg.register_handler("libpng", 0xB4EADCDDu, "png_destroy_info_struct", &not_implemented, false);
    reg.register_handler("libpng", 0x211A764Au, "png_destroy_read_struct", &not_implemented, false);
    reg.register_handler("libpng", 0x2CB9F5BCu, "png_destroy_write_struct", &not_implemented, false);
    reg.register_handler("libpng", 0x38F12307u, "png_get_IHDR", &not_implemented, false);
    reg.register_handler("libpng", 0x8F07ABC9u, "png_get_bit_depth", &not_implemented, false);
    reg.register_handler("libpng", 0x67EF4D65u, "png_get_channels", &not_implemented, false);
    reg.register_handler("libpng", 0xDB5BFE20u, "png_get_color_type", &not_implemented, false);
    reg.register_handler("libpng", 0x806D225Cu, "png_get_compression_buffer_size", &not_implemented, false);
    reg.register_handler("libpng", 0x9C03DD98u, "png_get_compression_type", &not_implemented, false);
    reg.register_handler("libpng", 0x16C92089u, "png_get_error_ptr", &not_implemented, false);
    reg.register_handler("libpng", 0xAA1EE10Fu, "png_get_filter_type", &not_implemented, false);
    reg.register_handler("libpng", 0x518922E5u, "png_get_image_height", &not_implemented, false);
    reg.register_handler("libpng", 0xE6D00C8Bu, "png_get_image_width", &not_implemented, false);
    reg.register_handler("libpng", 0xFB6AD168u, "png_get_interlace_type", &not_implemented, false);
    reg.register_handler("libpng", 0xEE1C42F5u, "png_get_io_ptr", &not_implemented, false);
    reg.register_handler("libpng", 0x596C9364u, "png_get_libpng_ver", &not_implemented, false);
    reg.register_handler("libpng", 0x49ABC215u, "png_get_pixels_per_meter", &not_implemented, false);
    reg.register_handler("libpng", 0x34FF569Fu, "png_get_rowbytes", &not_implemented, false);
    reg.register_handler("libpng", 0x2CF371C7u, "png_get_rows", &not_implemented, false);
    reg.register_handler("libpng", 0x77D426FAu, "png_get_signature", &not_implemented, false);
    reg.register_handler("libpng", 0x966E245Au, "png_get_valid", &not_implemented, false);
    reg.register_handler("libpng", 0xC508FBAEu, "png_get_x_offset_microns", &not_implemented, false);
    reg.register_handler("libpng", 0x78BF1620u, "png_get_x_offset_pixels", &not_implemented, false);
    reg.register_handler("libpng", 0xA1420092u, "png_get_x_pixels_per_meter", &not_implemented, false);
    reg.register_handler("libpng", 0x832391D8u, "png_get_y_offset_microns", &not_implemented, false);
    reg.register_handler("libpng", 0xB6CD1937u, "png_get_y_offset_pixels", &not_implemented, false);
    reg.register_handler("libpng", 0x888485BCu, "png_get_y_pixels_per_meter", &not_implemented, false);
    reg.register_handler("libpng", 0x9CF260A4u, "png_info_init_3", &not_implemented, false);
    reg.register_handler("libpng", 0x1C5575D5u, "png_init_io", &not_implemented, false);
    reg.register_handler("libpng", 0xB2290D1Au, "png_read_end", &not_implemented, false);
    reg.register_handler("libpng", 0xDDD91620u, "png_read_image", &not_implemented, false);
    reg.register_handler("libpng", 0xE327C974u, "png_read_info", &not_implemented, false);
    reg.register_handler("libpng", 0xAAB30565u, "png_read_row", &not_implemented, false);
    reg.register_handler("libpng", 0xD4F9270Du, "png_read_update_info", &not_implemented, false);
    reg.register_handler("libpng", 0xA95E38D3u, "png_set_IHDR", &not_implemented, false);
    reg.register_handler("libpng", 0x42001996u, "png_set_compression_buffer_size", &not_implemented, false);
    reg.register_handler("libpng", 0xDC830C64u, "png_set_compression_level", &not_implemented, false);
    reg.register_handler("libpng", 0x97273790u, "png_set_compression_mem_level", &not_implemented, false);
    reg.register_handler("libpng", 0x96FEBB16u, "png_set_compression_method", &not_implemented, false);
    reg.register_handler("libpng", 0x45B94A93u, "png_set_compression_strategy", &not_implemented, false);
    reg.register_handler("libpng", 0x05B97898u, "png_set_compression_window_bits", &not_implemented, false);
    reg.register_handler("libpng", 0xF71634C8u, "png_set_crc_action", &not_implemented, false);
    reg.register_handler("libpng", 0xF26EE1D8u, "png_set_error_fn", &not_implemented, false);
    reg.register_handler("libpng", 0x5DBA44FEu, "png_set_expand", &not_implemented, false);
    reg.register_handler("libpng", 0x3A230E18u, "png_set_expand_gray_1_2_4_to_8", &not_implemented, false);
    reg.register_handler("libpng", 0x56488D04u, "png_set_filler", &not_implemented, false);
    reg.register_handler("libpng", 0x25B86FCCu, "png_set_filter", &not_implemented, false);
    reg.register_handler("libpng", 0xC2CF0FF7u, "png_set_longjmp_fn", &not_implemented, false);
    reg.register_handler("libpng", 0x7333E75Au, "png_set_packing", &not_implemented, false);
    reg.register_handler("libpng", 0x4C597BB0u, "png_set_palette_to_rgb", &not_implemented, false);
    reg.register_handler("libpng", 0x1BDFF258u, "png_set_read_fn", &not_implemented, false);
    reg.register_handler("libpng", 0xE65B8CCDu, "png_set_read_status_fn", &not_implemented, false);
    reg.register_handler("libpng", 0xDAB724F8u, "png_set_rows", &not_implemented, false);
    reg.register_handler("libpng", 0x1A1F232Fu, "png_set_sig_bytes", &not_implemented, false);
    reg.register_handler("libpng", 0x26F5F341u, "png_set_strip_16", &not_implemented, false);
    reg.register_handler("libpng", 0x2DA09328u, "png_set_tRNS_to_alpha", &not_implemented, false);
    reg.register_handler("libpng", 0x86D1D464u, "png_set_write_fn", &not_implemented, false);
    reg.register_handler("libpng", 0x3E479676u, "png_set_write_status_fn", &not_implemented, false);
    reg.register_handler("libpng", 0xD4E37F9Fu, "png_sig_cmp", &not_implemented, false);
    reg.register_handler("libpng", 0xDB1549DFu, "png_start_read_image", &not_implemented, false);
    reg.register_handler("libpng", 0x1482C41Au, "png_warning", &not_implemented, false);
    reg.register_handler("libpng", 0x6F3BFE3Au, "png_write_chunk", &not_implemented, false);
    reg.register_handler("libpng", 0xA3581C2Au, "png_write_chunk_data", &not_implemented, false);
    reg.register_handler("libpng", 0x9A7A25D6u, "png_write_chunk_end", &not_implemented, false);
    reg.register_handler("libpng", 0xE0C30F0Bu, "png_write_chunk_start", &not_implemented, false);
    reg.register_handler("libpng", 0xB0A3C492u, "png_write_end", &not_implemented, false);
    reg.register_handler("libpng", 0x7BC7020Cu, "png_write_image", &not_implemented, false);
    reg.register_handler("libpng", 0xD967E431u, "png_write_info", &not_implemented, false);
    reg.register_handler("libpng", 0x769D7C3Eu, "png_write_info_before_PLTE", &not_implemented, false);
    reg.register_handler("libpng", 0x03FF4CFCu, "png_write_row", &not_implemented, false);
    reg.register_handler("libpng", 0x753C7F04u, "png_write_rows", &not_implemented, false);
    reg.register_handler("libpng", 0x0C8288B5u, "png_write_sig", &not_implemented, false);
    reg.register_handler("libpspftp", 0x37AA6C8Eu, "ftpAPPE", &not_implemented, false);
    reg.register_handler("libpspftp", 0x930386EAu, "ftpCWD", &not_implemented, false);
    reg.register_handler("libpspftp", 0x43556842u, "ftpClean", &not_implemented, false);
    reg.register_handler("libpspftp", 0x37F497EBu, "ftpConnect", &not_implemented, false);
    reg.register_handler("libpspftp", 0x27FDE222u, "ftpDELE", &not_implemented, false);
    reg.register_handler("libpspftp", 0xBBB22CB4u, "ftpDisconnect", &not_implemented, false);
    reg.register_handler("libpspftp", 0x3F5DA38Du, "ftpInit", &not_implemented, false);
    reg.register_handler("libpspftp", 0x5AD8C8ECu, "ftpLIST", &not_implemented, false);
    reg.register_handler("libpspftp", 0xE0A34D9Au, "ftpLogin", &not_implemented, false);
    reg.register_handler("libpspftp", 0x6F08D180u, "ftpMKD", &not_implemented, false);
    reg.register_handler("libpspftp", 0x7C7BAEBDu, "ftpRETR", &not_implemented, false);
    reg.register_handler("libpspftp", 0x5C214B09u, "ftpRMD", &not_implemented, false);
    reg.register_handler("libpspftp", 0x7F2D2871u, "ftpSTOR", &not_implemented, false);
    reg.register_handler("libpspftp", 0xDF797381u, "ftpdExitHandler", &not_implemented, false);
    reg.register_handler("libpspftp", 0xF879ADEEu, "ftpdGetDevice", &not_implemented, false);
    reg.register_handler("libpspftp", 0x9384FEB9u, "ftpdLoop", &not_implemented, false);
    reg.register_handler("libpspftp", 0xFB54A5EDu, "ftpdSetDevice", &not_implemented, false);
    reg.register_handler("libpspftp", 0xABB2CEA8u, "ftpdSetMsgHandler", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0x018C3EACu, "pspDecompress", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0xE1826CB7u, "pspDecryptIPL1", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0xDCE318A9u, "pspDecryptIPL3", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0xB081FD37u, "pspDecryptPRX", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0xD31CB80Au, "pspDecryptTable", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0x40ADB206u, "pspLinearizeIPL2", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0x10360D7Du, "pspSignCheck", &not_implemented, false);
    reg.register_handler("pspDecrypt", 0x73B49CE2u, "pspUnsignCheck", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0x018C3EACu, "pspDecompress", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0xE1826CB7u, "pspDecryptIPL1", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0xDCE318A9u, "pspDecryptIPL3", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0xB081FD37u, "pspDecryptPRX", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0xD31CB80Au, "pspDecryptTable", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0x40ADB206u, "pspLinearizeIPL2", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0x10360D7Du, "pspSignCheck", &not_implemented, false);
    reg.register_handler("pspDecrypt_driver", 0x73B49CE2u, "pspUnsignCheck", &not_implemented, false);
    reg.register_handler("pspIplUpdate", 0x282EDFECu, "pspIplUpdateClearIpl", &not_implemented, false);
    reg.register_handler("pspIplUpdate", 0xAD923E2Fu, "pspIplUpdateGetIpl", &not_implemented, false);
    reg.register_handler("pspIplUpdate", 0xF7EF8E3Fu, "pspIplUpdateSetIpl", &not_implemented, false);
    reg.register_handler("pspIplUpdate_driver", 0x282EDFECu, "pspIplUpdateClearIpl", &not_implemented, false);
    reg.register_handler("pspIplUpdate_driver", 0xAD923E2Fu, "pspIplUpdateGetIpl", &not_implemented, false);
    reg.register_handler("pspIplUpdate_driver", 0xF7EF8E3Fu, "pspIplUpdateSetIpl", &not_implemented, false);
    reg.register_handler("pspPSAR", 0x9C91DD9Du, "pspPSARGetNextFile", &not_implemented, false);
    reg.register_handler("pspPSAR", 0x56C924E1u, "pspPSARInit", &not_implemented, false);
    reg.register_handler("pspPSAR", 0xC907D012u, "pspPSARSetBufferPosition", &not_implemented, false);
    reg.register_handler("pspPSAR_driver", 0x9C91DD9Du, "pspPSARGetNextFile", &not_implemented, false);
    reg.register_handler("pspPSAR_driver", 0x56C924E1u, "pspPSARInit", &not_implemented, false);
    reg.register_handler("pspPSAR_driver", 0xC907D012u, "pspPSARSetBufferPosition", &not_implemented, false);
    reg.register_handler("pspUsbDevice", 0xB3CF0329u, "pspUsbDeviceFinishDevice", &not_implemented, false);
    reg.register_handler("pspUsbDevice", 0xD4D90520u, "pspUsbDeviceSetDevice", &not_implemented, false);
    reg.register_handler("pspav", 0xC52E1F12u, "pspavPlayAT3", &not_implemented, false);
    reg.register_handler("pspav", 0xAD5E3793u, "pspavPlayGamePMF", &not_implemented, false);
    reg.register_handler("pspav", 0x07EC66E6u, "pspavPlayVideoFile", &not_implemented, false);
    reg.register_handler("pspav", 0xA405590Au, "pspavResetAt3Data", &not_implemented, false);
    reg.register_handler("pspav", 0xEC38D2C9u, "pspavSetAt3Data", &not_implemented, false);
    reg.register_handler("psplink", 0x3E371C7Au, "_apiHookHandle", &not_implemented, false);
    reg.register_handler("psplink", 0x4285B6A4u, "_apiHookReturn", &not_implemented, false);
    reg.register_handler("psplink", 0xCBA8647Du, "apiHookByName", &not_implemented, false);
    reg.register_handler("psplink", 0x4ED59445u, "apiHookByNid", &not_implemented, false);
    reg.register_handler("psplink", 0x0A72C44Eu, "apiHookRegisterUserDispatch", &not_implemented, false);
    reg.register_handler("psplink", 0xB03642D9u, "psplinkExitShell", &not_implemented, false);
    reg.register_handler("psplink", 0x670C6041u, "psplinkPresent", &not_implemented, false);
    reg.register_handler("psplink", 0x8F31ACE7u, "psplinkReferModule", &not_implemented, false);
    reg.register_handler("psplink", 0x754F9BB8u, "psplinkReferModuleByName", &not_implemented, false);
    reg.register_handler("psplink", 0x4A45386Du, "psplinkReset", &not_implemented, false);
    reg.register_handler("psplink_driver", 0xCBA8647Du, "apiHookByName", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x4ED59445u, "apiHookByNid", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x45EAC8C0u, "debugBreakThread", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x0B7159E4u, "debugDeleteBP", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x90440E35u, "debugDisableBP", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x4821391Eu, "debugEnableBP", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x8BE7EA9Bu, "debugFindBPByIndex", &not_implemented, false);
    reg.register_handler("psplink_driver", 0xA79585AAu, "debugRegisterEventHandler", &not_implemented, false);
    reg.register_handler("psplink_driver", 0xFCF4D9D3u, "debugSetBP", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x4FD9B166u, "debugUnregisterEventHandler", &not_implemented, false);
    reg.register_handler("psplink_driver", 0xDA0CE45Eu, "debugWaitDebugEvent", &not_implemented, false);
    reg.register_handler("psplink_driver", 0xB03642D9u, "psplinkExitShell", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x0D4438D3u, "psplinkGetFullThreadContext", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x670C6041u, "psplinkPresent", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x8F31ACE7u, "psplinkReferModule", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x754F9BB8u, "psplinkReferModuleByName", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x2FF7228Eu, "psplinkReferThreadsByModule", &not_implemented, false);
    reg.register_handler("psplink_driver", 0x4A45386Du, "psplinkReset", &not_implemented, false);
    reg.register_handler("stargate", 0x6CCE76C5u, "hideIoDread", &not_implemented, false);
    reg.register_handler("stargate", 0x781E0C8Fu, "myCtrlPeekBufferNegative", &not_implemented, false);
    reg.register_handler("stargate", 0x23CA99FBu, "myCtrlPeekBufferPositive", &not_implemented, false);
    reg.register_handler("stargate", 0xEDDA97E8u, "myCtrlReadBufferNegative", &not_implemented, false);
    reg.register_handler("stargate", 0x78115CF4u, "myCtrlReadBufferPositive", &not_implemented, false);
    reg.register_handler("stargate", 0x747A373Eu, "myIoClose", &not_implemented, false);
    reg.register_handler("stargate", 0x35BC63C2u, "myIoCloseAsync", &not_implemented, false);
    reg.register_handler("stargate", 0x5C2D3A6Au, "myIoIoctl", &not_implemented, false);
    reg.register_handler("stargate", 0x0F62096Eu, "myIoIoctlAsync", &not_implemented, false);
    reg.register_handler("stargate", 0x7C8EFE7Du, "myIoOpen", &not_implemented, false);
    reg.register_handler("stargate", 0xAAB9632Fu, "myIoOpenAsync", &not_implemented, false);
    reg.register_handler("stargate", 0x61E47108u, "myIoPollAsync", &not_implemented, false);
    reg.register_handler("stargate", 0x10F43689u, "myIoWaitAsyncCB", &not_implemented, false);
    reg.register_handler("stargate", 0xF104524Cu, "myKernelLoadModule", &not_implemented, false);
    reg.register_handler("stargate", 0x0DE49D3Fu, "myKernelLoadModuleNpDrm", &not_implemented, false);
    reg.register_handler("stargate", 0x1D211ABCu, "myNpDrmEdataGetDataSize", &not_implemented, false);
    reg.register_handler("stargate", 0x40CC6373u, "myNpDrmEdataSetupKey", &not_implemented, false);
    reg.register_handler("stargate", 0xF7AD5C92u, "myNpDrmRenameCheck", &not_implemented, false);
    reg.register_handler("stargate", 0x325FE63Au, "myUtilityLoadModule", &not_implemented, false);
    reg.register_handler("stargate", 0x568839DCu, "myUtilityUnloadModule", &not_implemented, false);
    reg.register_handler("unarchive", 0xF6EC2A3Au, "unarchiveFile", &not_implemented, false);
    reg.register_handler("xmbiso", 0xA6C20C6Eu, "gamechstat", &not_implemented, false);
    reg.register_handler("xmbiso", 0x3BA3B174u, "gameclose", &not_implemented, false);
    reg.register_handler("xmbiso", 0x105A3208u, "gamedclose", &not_implemented, false);
    reg.register_handler("xmbiso", 0xD286414Fu, "gamedopen", &not_implemented, false);
    reg.register_handler("xmbiso", 0x3AD99572u, "gamedread", &not_implemented, false);
    reg.register_handler("xmbiso", 0xB544667Du, "gamegetstat", &not_implemented, false);
    reg.register_handler("xmbiso", 0xB0E3F67Fu, "gameloadexec", &not_implemented, false);
    reg.register_handler("xmbiso", 0xBF1FEA83u, "gamelseek", &not_implemented, false);
    reg.register_handler("xmbiso", 0x5630DFEDu, "gameopen", &not_implemented, false);
    reg.register_handler("xmbiso", 0xB1A1436Eu, "gameread", &not_implemented, false);
    reg.register_handler("xmbiso", 0x869838D4u, "gameremove", &not_implemented, false);
    reg.register_handler("xmbiso", 0x4E666201u, "gamerename", &not_implemented, false);
    reg.register_handler("xmbiso", 0x7C251E13u, "gamermdir", &not_implemented, false);
    reg.register_handler("xmbiso", 0x77806967u, "homebrewloadexec", &not_implemented, false);
    reg.register_handler("xmbiso", 0x9F330FFEu, "myIoMkdir", &not_implemented, false);
    reg.register_handler("xmbiso", 0x59B1D93Cu, "umdLoadExec", &not_implemented, false);
    reg.register_handler("xmbiso", 0x3AF365F8u, "umdLoadExecUpdater", &not_implemented, false);
    reg.register_handler("xmbiso", 0xF3FF4453u, "umdemuloadexec", &not_implemented, false);
    reg.register_handler("sceBase64", 0x43543731u, "sceBase64_43543731", &not_implemented, false);
    reg.register_handler("sceBase64", 0x3AE99AAFu, "sceBase64_3AE99AAF", &not_implemented, false);
}

} // namespace anypsp::prx

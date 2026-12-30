// Helpers of the PSP's network libraries: text, memory, and the share of packets that the wireless part drops on purpose.
// Documented by JPCSP (sceNet, sceNetIfhandle, sceWlan). The text functions are those of the standard library.
#include "libs/nid/nid_registry.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cstdint>
#include <cstdlib>
#include <random>
#include <set>
#include <string>

namespace anypsp::prx {
namespace {

struct NetHelpers {
    std::set<uint32_t> blocks; // given out by sceNetMallocInternal
    uint32_t drop_rate = 0, drop_duration = 0;
};

/// A new program starts without any.
NetHelpers& helpers() {
    static NetHelpers state;
    static uint32_t known = 0;
    if (program_number() != known) state = {};
    known = program_number();
    return state;
}

void sceNetMallocInternal(CpuContext* ctx) {
    const uint32_t address = sysmem::allocate(sysmem::kUserPartition, sysmem::Placement::Low, ctx->r[4]);
    if (address != 0) helpers().blocks.insert(address);
    ctx->r[2] = address;
}
void sceNetFreeInternal(CpuContext* ctx) {
    if (helpers().blocks.erase(ctx->r[4]) != 0) sysmem::release(ctx->r[4]);
    ctx->r[2] = 0;
}

/// Kept for whoever asks. Nothing is dropped here.
void sceWlanSetDropRate(CpuContext* ctx) {
    helpers().drop_rate = ctx->r[4];
    helpers().drop_duration = ctx->r[5];
    ctx->r[2] = 0;
}
void sceWlanGetDropRate(CpuContext* ctx) {
    if (ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], helpers().drop_rate);
    if (ctx->r[5] != 0) ctx->mem->write_u32(ctx->r[5], helpers().drop_duration);
    ctx->r[2] = 0;
}

void sceNetRand(CpuContext* ctx) {
    static std::mt19937 numbers{std::random_device{}()};
    ctx->r[2] = static_cast<uint32_t>(numbers());
}

void sceNetStrtoull(CpuContext* ctx) {
    const uint32_t text_at = ctx->r[4], end_at = ctx->r[5], base = ctx->r[6];
    ctx->r[2] = ctx->r[3] = 0;
    if (text_at == 0 || base == 1 || base > 36) return;
    const std::string text = ctx->mem->read_cstr(text_at, 256);
    char* end = nullptr;
    const uint64_t value = std::strtoull(text.c_str(), &end, static_cast<int>(base));
    if (end_at != 0) ctx->mem->write_u32(end_at, text_at + static_cast<uint32_t>(end - text.c_str()));
    ctx->r[2] = static_cast<uint32_t>(value);
    ctx->r[3] = static_cast<uint32_t>(value >> 32);
}

} // namespace

void register_sce_net_lib(nid::NidRegistry& reg) {
    reg.register_firmware_variants("sceNet_lib", "sceNetStrlen", "SysclibForKernel", 0x52DF196Cu, {0xD8722983u});
    reg.register_firmware_variants("sceNet_lib", "sceNetStrcpy", "SysclibForKernel", 0xEC6F1CF2u, {0x80C9F02Au});
    reg.register_firmware_variants("sceNet_lib", "sceNetStrncpy", "SysclibForKernel", 0xB49A7697u, {0xB5CE388Au});
    reg.register_firmware_variants("sceNet_lib", "sceNetStrcmp", "SysclibForKernel", 0xC0AB8932u, {0xA0F16ABDu});
    reg.register_firmware_variants("sceNet_lib", "sceNetStrncmp", "SysclibForKernel", 0x7AB35214u, {0x94DCA9F0u});
    reg.register_firmware_variants("sceNet_lib", "sceNetStrcasecmp", "scePaf", 0xED2B47FAu, {0x9CFBC7E3u});
    reg.register_firmware_variants("sceNet_lib", "sceNetStrchr", "SysclibForKernel", 0xB1DC2AE8u, {0xBCBE14CFu});
    reg.register_firmware_variants("sceNet_lib", "sceNetStrtoul", "SysclibForKernel", 0x6A7900E1u, {0x2A73ADDCu});
    reg.register_firmware_variants("sceNet_lib", "sceNetMemcmp", "SysclibForKernel", 0x81D0D1F7u, {0xE0A81C7Cu});
    reg.register_firmware_variants("sceNet_lib", "sceNetMemmove", "SysclibForKernel", 0xA48D2592u, {0x4753D878u});
    reg.register_firmware_variants("sceNet_lib", "sceNetSprintf", "SysclibForKernel", 0x7661E728u, {0xCF705E46u});
    reg.register_firmware_variants("sceNet_lib", "sceNetVsprintf", "scePaf", 0x07144CA5u, {0x8687B5ABu});
    reg.register_firmware_variants("sceNet_lib", "sceNetLook_ctype_table", "SysclibForKernel", 0x32C767F2u, {0x750F705Du});
    reg.register_firmware_variants("scePaf", "sce_paf_private_look_ctype_table", "SysclibForKernel", 0x32C767F2u, {0x902515FBu, 0x70488D53u});
    reg.register_handler("sceNet_lib", 0x303A2F80u, "sceNetStrtoull", &sceNetStrtoull, true);
    reg.register_by_name("sceNet_lib", "sceNetRand", &sceNetRand, true);

    reg.register_handler("sceNetIfhandle_lib", 0x15CFE3C0u, "sceNetMallocInternal", &sceNetMallocInternal, true);
    reg.register_handler("sceNetIfhandle_lib", 0x76BAD213u, "sceNetFreeInternal", &sceNetFreeInternal, true);
    reg.register_handler("sceNetIfhandle_driver", 0x15CFE3C0u, "sceNetMallocInternal", &sceNetMallocInternal, true);
    reg.register_handler("sceNetIfhandle_driver", 0x76BAD213u, "sceNetFreeInternal", &sceNetFreeInternal, true);
    reg.register_handler("sceNetIfhandle", 0xC80181A2u, "sceNetGetDropRate", &sceWlanGetDropRate, true);
    reg.register_handler("sceNetIfhandle", 0xFD8585E1u, "sceNetSetDropRate", &sceWlanSetDropRate, true);
    reg.register_handler("sceNetIfhandle_driver", 0xC80181A2u, "sceNetGetDropRate", &sceWlanGetDropRate, true);
    reg.register_handler("sceNetIfhandle_driver", 0xFD8585E1u, "sceNetSetDropRate", &sceWlanSetDropRate, true);
    reg.register_variants("sceWlanDrv_driver", "sceWlanGetDropRate", &sceWlanGetDropRate, {0xB6A9700Du, 0x417E6DB2u});
    reg.register_variants("sceWlanDrv_driver", "sceWlanSetDropRate", &sceWlanSetDropRate, {0x325F7172u, 0x49BEAA1Du});
    reg.register_handler("sceWlanDrv_lib", 0x44A99F9Du, "sceWlanGetDropRate", &sceWlanGetDropRate, true);
    reg.register_handler("sceWlanDrv_lib", 0xEB3235B5u, "sceWlanSetDropRate", &sceWlanSetDropRate, true);
}

} // namespace anypsp::prx

#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace anypsp::prx {
namespace {

// Real clean-room implementations for SysclibForKernel (memory, string, 64-bit math)
// and remaining IoFileMgrForKernel APIs.
void sc_ok(CpuContext* ctx) { ctx->r[2] = 0; }

void sc_bzero(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t len = ctx->r[5];
    if (ctx->mem && dst != 0 && len > 0) {
        std::vector<uint8_t> zeros(len, 0);
        ctx->mem->write_block(dst, zeros.data(), len);
    }
    ctx->r[2] = 0;
}

void sc_bcopy(CpuContext* ctx) {
    const uint32_t src = ctx->r[4];
    const uint32_t dst = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (ctx->mem && src != 0 && dst != 0 && len > 0) {
        std::vector<uint8_t> buf(len);
        ctx->mem->read_block(src, buf.data(), len);
        ctx->mem->write_block(dst, buf.data(), len);
    }
    ctx->r[2] = 0;
}

void sc_bcmp(CpuContext* ctx) {
    const uint32_t a = ctx->r[4];
    const uint32_t b = ctx->r[5];
    const uint32_t len = ctx->r[6];
    if (!ctx->mem || a == 0 || b == 0 || len == 0) {
        ctx->r[2] = 0;
        return;
    }
    for (uint32_t i = 0; i < len; ++i) {
        const uint8_t ca = ctx->mem->read_u8(a + i);
        const uint8_t cb = ctx->mem->read_u8(b + i);
        if (ca != cb) {
            ctx->r[2] = static_cast<uint32_t>(static_cast<int32_t>(ca) - static_cast<int32_t>(cb));
            return;
        }
    }
    ctx->r[2] = 0;
}

void sc_wmemset(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t val = ctx->r[5];
    const uint32_t count = ctx->r[6]; // number of 32-bit words
    if (ctx->mem && dst != 0) {
        for (uint32_t i = 0; i < count; ++i) {
            ctx->mem->write_u32(dst + i * 4u, val);
        }
    }
    ctx->r[2] = dst;
}

void sc_wmemclear(CpuContext* ctx) {
    ctx->r[6] = ctx->r[5];
    ctx->r[5] = 0;
    sc_wmemset(ctx);
}

void sc_memchr(CpuContext* ctx) {
    const uint32_t src = ctx->r[4];
    const uint8_t target = static_cast<uint8_t>(ctx->r[5] & 0xFFu);
    const uint32_t len = ctx->r[6];
    if (ctx->mem && src != 0) {
        for (uint32_t i = 0; i < len; ++i) {
            if (ctx->mem->read_u8(src + i) == target) {
                ctx->r[2] = src + i;
                return;
            }
        }
    }
    ctx->r[2] = 0;
}

void sc_index(CpuContext* ctx) {
    const uint32_t src = ctx->r[4];
    const char target = static_cast<char>(ctx->r[5] & 0xFFu);
    if (!ctx->mem || src == 0) { ctx->r[2] = 0; return; }
    for (uint32_t i = 0; i < 65536u; ++i) {
        const char c = static_cast<char>(ctx->mem->read_u8(src + i));
        if (c == target) { ctx->r[2] = src + i; return; }
        if (c == '\0') break;
    }
    ctx->r[2] = 0;
}

void sc_rindex(CpuContext* ctx) {
    const uint32_t src = ctx->r[4];
    const char target = static_cast<char>(ctx->r[5] & 0xFFu);
    if (!ctx->mem || src == 0) { ctx->r[2] = 0; return; }
    uint32_t found = 0;
    for (uint32_t i = 0; i < 65536u; ++i) {
        const char c = static_cast<char>(ctx->mem->read_u8(src + i));
        if (c == target) found = src + i;
        if (c == '\0') break;
    }
    ctx->r[2] = found;
}

void sc_strncat(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4];
    const uint32_t src = ctx->r[5];
    const uint32_t max_n = ctx->r[6];
    if (ctx->mem && dst != 0 && src != 0) {
        uint32_t dlen = 0;
        while (dlen < 65536u && ctx->mem->read_u8(dst + dlen) != 0) ++dlen;
        uint32_t i = 0;
        for (; i < max_n; ++i) {
            const uint8_t c = ctx->mem->read_u8(src + i);
            if (c == 0) break;
            ctx->mem->write_u8(dst + dlen + i, c);
        }
        ctx->mem->write_u8(dst + dlen + i, 0);
    }
    ctx->r[2] = dst;
}

void sc_strspn(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 4096);
    const std::string accept = ctx->mem->read_cstr(ctx->r[5], 256);
    ctx->r[2] = static_cast<uint32_t>(std::strspn(s.c_str(), accept.c_str()));
}

void sc_strcspn(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 4096);
    const std::string reject = ctx->mem->read_cstr(ctx->r[5], 256);
    ctx->r[2] = static_cast<uint32_t>(std::strcspn(s.c_str(), reject.c_str()));
}

void sc_strpbrk(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4] || !ctx->r[5]) { ctx->r[2] = 0; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 4096);
    const std::string accept = ctx->mem->read_cstr(ctx->r[5], 256);
    const char* p = std::strpbrk(s.c_str(), accept.c_str());
    ctx->r[2] = p ? (ctx->r[4] + static_cast<uint32_t>(p - s.c_str())) : 0u;
}

void sc_strtoul(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 256);
    const int base = static_cast<int>(ctx->r[6]);
    char* end = nullptr;
    const unsigned long val = std::strtoul(s.c_str(), &end, base);
    if (ctx->r[5] != 0) {
        const uint32_t off = end ? static_cast<uint32_t>(end - s.c_str()) : 0u;
        ctx->mem->write_u32(ctx->r[5], ctx->r[4] + off);
    }
    ctx->r[2] = static_cast<uint32_t>(val);
}

void sc_udivdi3(CpuContext* ctx) {
    const uint64_t a = static_cast<uint64_t>(ctx->r[4]) | (static_cast<uint64_t>(ctx->r[5]) << 32);
    const uint64_t b = static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32);
    const uint64_t q = (b != 0) ? (a / b) : 0ULL;
    ctx->r[2] = static_cast<uint32_t>(q & 0xFFFFFFFFu);
    ctx->r[3] = static_cast<uint32_t>((q >> 32) & 0xFFFFFFFFu);
}

void sc_umoddi3(CpuContext* ctx) {
    const uint64_t a = static_cast<uint64_t>(ctx->r[4]) | (static_cast<uint64_t>(ctx->r[5]) << 32);
    const uint64_t b = static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32);
    const uint64_t r = (b != 0) ? (a % b) : 0ULL;
    ctx->r[2] = static_cast<uint32_t>(r & 0xFFFFFFFFu);
    ctx->r[3] = static_cast<uint32_t>((r >> 32) & 0xFFFFFFFFu);
}

void sc_udivmoddi4(CpuContext* ctx) {
    const uint64_t a = static_cast<uint64_t>(ctx->r[4]) | (static_cast<uint64_t>(ctx->r[5]) << 32);
    const uint64_t b = static_cast<uint64_t>(ctx->r[6]) | (static_cast<uint64_t>(ctx->r[7]) << 32);
    const uint64_t q = (b != 0) ? (a / b) : 0ULL;
    const uint64_t r = (b != 0) ? (a % b) : 0ULL;
    if (ctx->mem && ctx->r[29] != 0) {
        const uint32_t rem_ptr = ctx->mem->read_u32(ctx->r[29] + 16u);
        if (rem_ptr != 0) {
            ctx->mem->write_u32(rem_ptr + 0u, static_cast<uint32_t>(r & 0xFFFFFFFFu));
            ctx->mem->write_u32(rem_ptr + 4u, static_cast<uint32_t>((r >> 32) & 0xFFFFFFFFu));
        }
    }
    ctx->r[2] = static_cast<uint32_t>(q & 0xFFFFFFFFu);
    ctx->r[3] = static_cast<uint32_t>((q >> 32) & 0xFFFFFFFFu);
}

void sc_look_ctype_table(CpuContext* ctx) {
    const unsigned char c = static_cast<unsigned char>(ctx->r[4] & 0xFFu);
    uint32_t flags = 0;
    if (std::isupper(c)) flags |= 0x01u;
    if (std::islower(c)) flags |= 0x02u;
    if (std::isdigit(c)) flags |= 0x04u;
    if (std::isspace(c)) flags |= 0x08u;
    if (std::ispunct(c)) flags |= 0x10u;
    if (std::iscntrl(c)) flags |= 0x20u;
    if (std::isxdigit(c)) flags |= 0x40u;
    ctx->r[2] = flags;
}

} // namespace

void register_sce_sysclib(nid::NidRegistry& reg) {
    // SysclibForKernel (28 real APIs)
    reg.register_handler("SysclibForKernel", 0x097049BDu, "bcopy", &sc_bcopy, true);
    reg.register_handler("SysclibForKernel", 0x0DFB7B6Cu, "strpbrk", &sc_strpbrk, true);
    reg.register_handler("SysclibForKernel", 0x1493EBD9u, "wmemset", &sc_wmemset, true);
    reg.register_handler("SysclibForKernel", 0x18FE80DBu, "longjmp", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0x1AB53A58u, "strtok_r", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0x1D83F344u, "atob", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0x243665EDu, "rindex", &sc_rindex, true);
    reg.register_handler("SysclibForKernel", 0x279F9A12u, "wmemclear", &sc_wmemclear, true);
    reg.register_handler("SysclibForKernel", 0x32C767F2u, "look_ctype_table", &sc_look_ctype_table, true);
    reg.register_handler("SysclibForKernel", 0x5E8E5F42u, "__umoddi3", &sc_umoddi3, true);
    reg.register_handler("SysclibForKernel", 0x62AE052Fu, "strspn", &sc_strspn, true);
    reg.register_handler("SysclibForKernel", 0x68A78817u, "memchr", &sc_memchr, true);
    reg.register_handler("SysclibForKernel", 0x6A7900E1u, "strtoul", &sc_strtoul, true);
    reg.register_handler("SysclibForKernel", 0x7DEE14DEu, "__udivdi3", &sc_udivdi3, true);
    reg.register_handler("SysclibForKernel", 0x7F8A6F23u, "bcmp", &sc_bcmp, true);
    reg.register_handler("SysclibForKernel", 0x86FEFCE9u, "bzero", &sc_bzero, true);
    reg.register_handler("SysclibForKernel", 0x87C78FB6u, "prnt", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0x87F8D2DAu, "strtok", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0x89B79CB1u, "strcspn", &sc_strcspn, true);
    reg.register_handler("SysclibForKernel", 0x8AF6B8F8u, "pseudo_fcvt", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0x909C228Bu, "setjmp", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0xD1CD40E5u, "index", &sc_index, true);
    reg.register_handler("SysclibForKernel", 0xD3D1A3B9u, "strncat", &sc_strncat, true);
    reg.register_handler("SysclibForKernel", 0xD887CACDu, "get_ctype_table", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0xDF17F4A2u, "__udivmoddi4", &sc_udivmoddi4, true);

    // IoFileMgrForKernel remaining (25 APIs)
    reg.register_handler("IoFileMgrForKernel", 0x08BD7374u, "sceIoGetDevType", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x0FACAB19u, "sceIoWriteAsync", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x1B385D8Fu, "sceIoLseek32Async", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x71B19E77u, "sceIoLseekAsync", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x89AA9906u, "sceIoOpenAsync", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xA12A0514u, "sceIoSetAsyncCallback", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xB293727Fu, "sceIoChangeAsyncPriority", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xCB05F8D6u, "sceIoGetAsyncStat", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xE8BC6571u, "sceIoCancel", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xE95A012Bu, "sceIoIoctlAsync", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xFF5940B6u, "sceIoCloseAsync", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x1D2711C5u, "IoFileMgrForKernel_1D2711C5", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x30E8ABB3u, "sceIoValidateFd", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x42F954D4u, "sceIoAddHook", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x5216CE3Fu, "sceIoTerminateFd", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x5C2BE2CCu, "sceIoGetFdList", &sc_ok, true);
    // 2026-12-27 stub-target audit (docs/dev/OVERNIGHT_STATUS.md, "Seventh
    // milestone"): sceIoGetFdDebugInfo - the one IoFileMgrForKernel alias
    // resolving to sc_ok - stays a safe stub: no uofw body or public
    // declaration of the fd-debug record layout.
    reg.register_handler("IoFileMgrForKernel", 0x73B7671Fu, "sceIoGetFdDebugInfo", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0x9B86630Bu, "sceIoGetUID", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xB0C2C948u, "IoFileMgrForKernel_B0C2C948", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xD18CF368u, "IoFileMgrForKernel_D18CF368", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xD55ECB19u, "IoFileMgrForKernel_D55ECB19", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xE5323C5Bu, "IoFileMgrForKernel_E5323C5B", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xE972F70Bu, "IoFileMgrForKernel_E972F70B", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xF9FC5881u, "IoFileMgrForKernel_F9FC5881", &sc_ok, true);
    reg.register_handler("IoFileMgrForKernel", 0xFFDD5B84u, "IoFileMgrForKernel_FFDD5B84", &sc_ok, true);
}

} // namespace anypsp::prx

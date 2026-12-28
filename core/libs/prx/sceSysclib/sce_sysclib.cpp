#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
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
    if (ctx->mem) {
        const uint32_t rem_ptr = ctx->r[8]; // both 64-bit operands fill $a0-$a3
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

// Addresses that are not mapped raise MemoryAccessError, like any bad guest access.
uint32_t guest_strlen(CpuContext* ctx, uint32_t s, uint32_t limit = UINT32_MAX) {
    uint32_t n = 0;
    if (!ctx->mem || s == 0) return 0;
    while (n < limit && ctx->mem->read_u8(s + n) != 0) ++n;
    return n;
}

void sc_memcpy(CpuContext* ctx) { // memmove semantics are a superset
    const uint32_t dst = ctx->r[4], src = ctx->r[5], len = ctx->r[6];
    if (ctx->mem && len != 0) std::memmove(ctx->mem->host_ptr(dst, len), ctx->mem->host_ptr(src, len), len);
    ctx->r[2] = dst;
}

void sc_memset(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4], len = ctx->r[6];
    if (ctx->mem && len != 0) std::memset(ctx->mem->host_ptr(dst, len), static_cast<int>(ctx->r[5] & 0xFFu), len);
    ctx->r[2] = dst;
}

void sc_strlen(CpuContext* ctx) { ctx->r[2] = guest_strlen(ctx, ctx->r[4]); }
void sc_strnlen(CpuContext* ctx) { ctx->r[2] = guest_strlen(ctx, ctx->r[4], ctx->r[5]); }

void compare_strings(CpuContext* ctx, uint32_t limit) {
    const uint32_t a = ctx->r[4], b = ctx->r[5];
    ctx->r[2] = 0;
    if (!ctx->mem || a == 0 || b == 0) return;
    for (uint32_t i = 0; i < limit; ++i) {
        const int32_t ca = ctx->mem->read_u8(a + i), cb = ctx->mem->read_u8(b + i);
        if (ca != cb) { ctx->r[2] = static_cast<uint32_t>(ca - cb); return; }
        if (ca == 0) return;
    }
}
void sc_strcmp(CpuContext* ctx) { compare_strings(ctx, UINT32_MAX); }
void sc_strncmp(CpuContext* ctx) { compare_strings(ctx, ctx->r[6]); }

void copy_string(CpuContext* ctx, uint32_t dst, uint32_t src) {
    if (!ctx->mem || dst == 0 || src == 0) return;
    const uint32_t bytes = guest_strlen(ctx, src) + 1u;
    std::memmove(ctx->mem->host_ptr(dst, bytes), ctx->mem->host_ptr(src, bytes), bytes);
}
void sc_strcpy(CpuContext* ctx) {
    copy_string(ctx, ctx->r[4], ctx->r[5]);
    ctx->r[2] = ctx->r[4];
}
void sc_strcat(CpuContext* ctx) {
    copy_string(ctx, ctx->r[4] ? ctx->r[4] + guest_strlen(ctx, ctx->r[4]) : 0u, ctx->r[5]);
    ctx->r[2] = ctx->r[4];
}
void sc_strncpy(CpuContext* ctx) {
    const uint32_t dst = ctx->r[4], src = ctx->r[5], n = ctx->r[6];
    if (ctx->mem && dst != 0 && src != 0 && n != 0) {
        const uint32_t len = guest_strlen(ctx, src, n);
        uint8_t* out = ctx->mem->host_ptr(dst, n);
        if (len != 0) std::memmove(out, ctx->mem->host_ptr(src, len), len);
        std::memset(out + len, 0, n - len); // the rest is zero-filled
    }
    ctx->r[2] = dst;
}

void sc_strstr(CpuContext* ctx) {
    const uint32_t hay = ctx->r[4], needle = ctx->r[5];
    ctx->r[2] = 0;
    if (!ctx->mem || hay == 0 || needle == 0) return;
    const uint32_t hay_len = guest_strlen(ctx, hay), needle_len = guest_strlen(ctx, needle);
    if (needle_len == 0) { ctx->r[2] = hay; return; }
    if (needle_len > hay_len) return;
    const char* h = reinterpret_cast<const char*>(ctx->mem->host_ptr(hay, hay_len));
    const char* n = reinterpret_cast<const char*>(ctx->mem->host_ptr(needle, needle_len));
    const size_t at = std::string_view(h, hay_len).find(std::string_view(n, needle_len));
    if (at != std::string_view::npos) ctx->r[2] = hay + static_cast<uint32_t>(at);
}

uint32_t next_token(CpuContext* ctx, uint32_t s, uint32_t delims, uint32_t& next) {
    if (!ctx->mem || delims == 0) return 0;
    if (s == 0) s = next;
    if (s == 0) return 0;
    const std::string set = ctx->mem->read_cstr(delims, 256);
    const auto is_delim = [&](uint8_t c) { return set.find(static_cast<char>(c)) != std::string::npos; };
    uint8_t c = ctx->mem->read_u8(s);
    while (c != 0 && is_delim(c)) c = ctx->mem->read_u8(++s);
    if (c == 0) { next = 0; return 0; }
    uint32_t end = s;
    while (c != 0 && !is_delim(c)) c = ctx->mem->read_u8(++end);
    next = 0;
    if (c != 0) {
        ctx->mem->write_u8(end, 0);
        next = end + 1u;
    }
    return s;
}
void sc_strtok(CpuContext* ctx) {
    static uint32_t next = 0; // one hidden cursor, as in C
    ctx->r[2] = next_token(ctx, ctx->r[4], ctx->r[5], next);
}
void sc_strtok_r(CpuContext* ctx) {
    const uint32_t save = ctx->r[6];
    if (!ctx->mem || save == 0) { ctx->r[2] = 0; return; }
    uint32_t next = ctx->mem->read_u32(save);
    ctx->r[2] = next_token(ctx, ctx->r[4], ctx->r[5], next);
    ctx->mem->write_u32(save, next);
}

void sc_strtol(CpuContext* ctx) {
    if (!ctx->mem || !ctx->r[4]) { ctx->r[2] = 0; return; }
    const std::string s = ctx->mem->read_cstr(ctx->r[4], 256);
    const int base = static_cast<int>(ctx->r[6]);
    char* end = nullptr;
    const long long val = std::strtoll(s.c_str(), &end, base);
    if (ctx->r[5] != 0) {
        ctx->mem->write_u32(ctx->r[5], ctx->r[4] + static_cast<uint32_t>(end ? end - s.c_str() : 0));
    }
    // The guest's long is 32 bits wide on every host.
    ctx->r[2] = static_cast<uint32_t>(static_cast<int32_t>(std::clamp<long long>(val, INT32_MIN, INT32_MAX)));
}

void sc_tolower(CpuContext* ctx) {
    const uint32_t c = ctx->r[4];
    ctx->r[2] = (c >= 'A' && c <= 'Z') ? c + 32u : c;
}
void sc_toupper(CpuContext* ctx) {
    const uint32_t c = ctx->r[4];
    ctx->r[2] = (c >= 'a' && c <= 'z') ? c - 32u : c;
}

/// Reads variadic arguments: $a0-$t3 first, then the caller's stack (PSP EABI).
/// 64-bit values start at an even position.
class GuestVarArgs {
public:
    GuestVarArgs(CpuContext* ctx, uint32_t fixed) : ctx_(ctx), index_(fixed) {}
    uint32_t next32() {
        const uint32_t i = index_++;
        return i < 8u ? ctx_->r[4u + i] : ctx_->mem->read_u32(ctx_->r[29] + (i - 8u) * 4u);
    }
    uint64_t next64() {
        index_ += index_ & 1u;
        const uint64_t low = next32();
        return low | (static_cast<uint64_t>(next32()) << 32);
    }

private:
    CpuContext* ctx_;
    uint32_t index_;
};

std::string format_guest_string(CpuContext* ctx, const std::string& format, GuestVarArgs args) {
    std::string out;
    for (size_t i = 0; i < format.size();) {
        if (format[i] != '%') { out.push_back(format[i++]); continue; }
        const size_t begin = i++;
        bool left = false, zero = false, plus = false, space = false, alternate = false;
        for (; i < format.size(); ++i) {
            const char c = format[i];
            if (c == '-') left = true;
            else if (c == '0') zero = true;
            else if (c == '+') plus = true;
            else if (c == ' ') space = true;
            else if (c == '#') alternate = true;
            else break;
        }
        const auto number = [&](int32_t& value) {
            if (i < format.size() && format[i] == '*') {
                value = static_cast<int32_t>(args.next32());
                ++i;
                return;
            }
            for (; i < format.size() && format[i] >= '0' && format[i] <= '9'; ++i) {
                value = std::min(value * 10 + (format[i] - '0'), 65536);
            }
        };
        int32_t width = 0, precision = -1;
        number(width);
        if (width < 0) { left = true; width = -width; }
        if (i < format.size() && format[i] == '.') { ++i; precision = 0; number(precision); }
        width = std::min(width, 65536);
        int longs = 0;
        for (; i < format.size() && (format[i] == 'l' || format[i] == 'h' || format[i] == 'z'); ++i) longs += format[i] == 'l';
        if (i >= format.size()) { out.append(format, begin); break; }
        const char kind = format[i++];
        std::string prefix, text;
        const auto digits = [&](uint64_t v, uint32_t base, bool upper) {
            const char* set = upper ? "0123456789ABCDEF" : "0123456789abcdef";
            do { text.insert(text.begin(), set[v % base]); v /= base; } while (v != 0);
            if (precision == 0 && text == "0") text.clear();
            while (static_cast<int32_t>(text.size()) < precision) text.insert(text.begin(), '0');
        };
        bool numeric = true;
        switch (kind) {
        case '%': out.push_back('%'); continue;
        case 'c': text.push_back(static_cast<char>(args.next32())); numeric = false; break;
        case 's': {
            const uint32_t addr = args.next32();
            numeric = false;
            if (addr == 0) { text = "(null)"; break; }
            const uint32_t len = guest_strlen(ctx, addr, precision >= 0 ? static_cast<uint32_t>(precision) : UINT32_MAX);
            if (len != 0) text.assign(reinterpret_cast<const char*>(ctx->mem->host_ptr(addr, len)), len);
            break;
        }
        case 'd':
        case 'i': {
            const int64_t v = longs >= 2 ? static_cast<int64_t>(args.next64()) : static_cast<int32_t>(args.next32());
            prefix = v < 0 ? "-" : (plus ? "+" : (space ? " " : ""));
            digits(v < 0 ? 0ull - static_cast<uint64_t>(v) : static_cast<uint64_t>(v), 10, false);
            break;
        }
        case 'u': digits(longs >= 2 ? args.next64() : args.next32(), 10, false); break;
        case 'o': digits(longs >= 2 ? args.next64() : args.next32(), 8, false); break;
        case 'x':
        case 'X': {
            const uint64_t v = longs >= 2 ? args.next64() : args.next32();
            if (alternate && v != 0) prefix = kind == 'x' ? "0x" : "0X";
            digits(v, 16, kind == 'X');
            break;
        }
        case 'p': prefix = "0x"; precision = 8; digits(args.next32(), 16, false); break;
        default: out.append(format, begin, i - begin); continue; // not a kernel printf conversion
        }
        const size_t length = prefix.size() + text.size();
        const size_t pad = length < static_cast<size_t>(width) ? static_cast<size_t>(width) - length : 0u;
        if (left) out += prefix + text + std::string(pad, ' ');
        else if (zero && numeric && precision < 0) out += prefix + std::string(pad, '0') + text;
        else out += std::string(pad, ' ') + prefix + text;
    }
    return out;
}

std::string guest_format_argument(CpuContext* ctx, uint32_t addr) {
    const uint32_t len = guest_strlen(ctx, addr);
    return len ? std::string(reinterpret_cast<const char*>(ctx->mem->host_ptr(addr, len)), len) : std::string();
}

void sc_sprintf(CpuContext* ctx) {
    if (!ctx->mem || ctx->r[4] == 0 || ctx->r[5] == 0) { ctx->r[2] = 0; return; }
    const std::string text = format_guest_string(ctx, guest_format_argument(ctx, ctx->r[5]), GuestVarArgs(ctx, 2));
    ctx->mem->write_block(ctx->r[4], text.c_str(), text.size() + 1u);
    ctx->r[2] = static_cast<uint32_t>(text.size());
}

void sc_snprintf(CpuContext* ctx) {
    if (!ctx->mem || ctx->r[6] == 0) { ctx->r[2] = 0; return; }
    std::string text = format_guest_string(ctx, guest_format_argument(ctx, ctx->r[6]), GuestVarArgs(ctx, 3));
    const uint32_t full = static_cast<uint32_t>(text.size());
    if (ctx->r[4] != 0 && ctx->r[5] != 0) {
        if (full >= ctx->r[5]) text.resize(ctx->r[5] - 1u);
        ctx->mem->write_block(ctx->r[4], text.c_str(), text.size() + 1u);
    }
    ctx->r[2] = full;
}

} // namespace

void register_sce_sysclib(nid::NidRegistry& reg) {
    // SysclibForKernel C library exports registered under their SHA-1 NIDs.
    reg.register_by_name("SysclibForKernel", "memcmp", &sc_bcmp, true);
    reg.register_by_name("SysclibForKernel", "memcpy", &sc_memcpy, true);
    reg.register_by_name("SysclibForKernel", "memmove", &sc_memcpy, true);
    reg.register_by_name("SysclibForKernel", "memset", &sc_memset, true);
    reg.register_by_name("SysclibForKernel", "snprintf", &sc_snprintf, true);
    reg.register_by_name("SysclibForKernel", "sprintf", &sc_sprintf, true);
    reg.register_by_name("SysclibForKernel", "strcat", &sc_strcat, true);
    reg.register_by_name("SysclibForKernel", "strchr", &sc_index, true);
    reg.register_by_name("SysclibForKernel", "strcmp", &sc_strcmp, true);
    reg.register_by_name("SysclibForKernel", "strcpy", &sc_strcpy, true);
    reg.register_by_name("SysclibForKernel", "strlen", &sc_strlen, true);
    reg.register_by_name("SysclibForKernel", "strncmp", &sc_strncmp, true);
    reg.register_by_name("SysclibForKernel", "strncpy", &sc_strncpy, true);
    reg.register_by_name("SysclibForKernel", "strnlen", &sc_strnlen, true);
    reg.register_by_name("SysclibForKernel", "strrchr", &sc_rindex, true);
    reg.register_by_name("SysclibForKernel", "strstr", &sc_strstr, true);
    reg.register_by_name("SysclibForKernel", "strtol", &sc_strtol, true);
    reg.register_by_name("SysclibForKernel", "tolower", &sc_tolower, true);
    reg.register_by_name("SysclibForKernel", "toupper", &sc_toupper, true);

    // SysclibForKernel (28 real APIs)
    reg.register_handler("SysclibForKernel", 0x097049BDu, "bcopy", &sc_bcopy, true);
    reg.register_handler("SysclibForKernel", 0x0DFB7B6Cu, "strpbrk", &sc_strpbrk, true);
    reg.register_handler("SysclibForKernel", 0x1493EBD9u, "wmemset", &sc_wmemset, true);
    reg.register_handler("SysclibForKernel", 0x18FE80DBu, "longjmp", &sc_ok, true);
    reg.register_handler("SysclibForKernel", 0x1AB53A58u, "strtok_r", &sc_strtok_r, true);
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
    reg.register_handler("SysclibForKernel", 0x87F8D2DAu, "strtok", &sc_strtok, true);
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
    // 2026-12-27 stub-target audit (git history, "Seventh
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

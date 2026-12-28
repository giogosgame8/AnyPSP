#pragma once

#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <string>

namespace anypsp::prx {

/// Reads variadic arguments, either from a call ($a0-$t3, then the caller's
/// stack) or from a va_list, which is a plain pointer in the PSP EABI.
/// 64-bit values are aligned to 8 bytes in both.
class GuestVarArgs {
public:
    GuestVarArgs(CpuContext* ctx, uint32_t fixed) : ctx_(ctx), index_(fixed) {}
    static GuestVarArgs from_va_list(CpuContext* ctx, uint32_t pointer) {
        GuestVarArgs args(ctx, 0);
        args.pointer_ = pointer;
        return args;
    }
    uint32_t next32() {
        if (pointer_ != 0) {
            const uint32_t value = ctx_->mem->read_u32(pointer_);
            pointer_ += 4;
            return value;
        }
        const uint32_t i = index_++;
        return i < 8u ? ctx_->r[4u + i] : ctx_->mem->read_u32(ctx_->r[29] + (i - 8u) * 4u);
    }
    uint64_t next64() {
        if (pointer_ != 0) pointer_ = (pointer_ + 7u) & ~7u;
        else index_ += index_ & 1u;
        const uint64_t low = next32();
        return low | (static_cast<uint64_t>(next32()) << 32);
    }

private:
    CpuContext* ctx_;
    uint32_t index_;
    uint32_t pointer_ = 0;
};

/// A guest string of 8-bit (char) or 16-bit (char16_t) characters.
template <typename Char>
std::basic_string<Char> read_guest_string(CpuContext* ctx, uint32_t addr, uint32_t limit = UINT32_MAX) {
    std::basic_string<Char> text;
    for (uint32_t i = 0; i < limit; ++i) {
        const Char c = sizeof(Char) == 1 ? static_cast<Char>(ctx->mem->read_u8(addr + i))
                                         : static_cast<Char>(ctx->mem->read_u16(addr + i * 2u));
        if (c == 0) break;
        text.push_back(c);
    }
    return text;
}

/// printf for guest arguments. Kernel printf has no floating point or wide
/// conversions; `user` enables them for the C libraries that do.
template <typename Char>
std::basic_string<Char> format_guest(CpuContext* ctx, const std::basic_string<Char>& format, GuestVarArgs args,
                                     bool user = false) {
    using String = std::basic_string<Char>;
    const auto widen = [](const std::string& s) { return String(s.begin(), s.end()); };
    String out;
    for (size_t i = 0; i < format.size();) {
        if (format[i] != '%') { out.push_back(format[i++]); continue; }
        const size_t begin = i++;
        bool left = false, zero = false, plus = false, space = false, alternate = false;
        for (; i < format.size(); ++i) {
            const Char c = format[i];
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
                value = std::min(value * 10 + static_cast<int32_t>(format[i] - '0'), 65536);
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
        const Char kind = format[i++];
        String prefix, text;
        const auto digits = [&](uint64_t v, uint32_t base, bool upper) {
            const char* set = upper ? "0123456789ABCDEF" : "0123456789abcdef";
            do { text.insert(text.begin(), static_cast<Char>(set[v % base])); v /= base; } while (v != 0);
            if (precision == 0 && text.size() == 1 && text[0] == '0') text.clear();
            while (static_cast<int32_t>(text.size()) < precision) text.insert(text.begin(), static_cast<Char>('0'));
        };
        bool numeric = true, exact = false;
        switch (kind) {
        case '%': out.push_back('%'); continue;
        case 'c': text.push_back(static_cast<Char>(args.next32())); numeric = false; break;
        case 's': {
            const uint32_t addr = args.next32();
            const uint32_t limit = precision >= 0 ? static_cast<uint32_t>(precision) : UINT32_MAX;
            numeric = false;
            if (addr == 0) { text = widen("(null)"); break; }
            if (user && longs != 0) {
                const std::u16string wide = read_guest_string<char16_t>(ctx, addr, limit);
                text.assign(wide.begin(), wide.end());
            } else {
                for (const char c : read_guest_string<char>(ctx, addr, limit))
                    text.push_back(static_cast<Char>(static_cast<unsigned char>(c)));
            }
            break;
        }
        case 'd':
        case 'i': {
            const int64_t v = longs >= 2 ? static_cast<int64_t>(args.next64()) : static_cast<int32_t>(args.next32());
            prefix = widen(v < 0 ? "-" : (plus ? "+" : (space ? " " : "")));
            digits(v < 0 ? 0ull - static_cast<uint64_t>(v) : static_cast<uint64_t>(v), 10, false);
            break;
        }
        case 'u': digits(longs >= 2 ? args.next64() : args.next32(), 10, false); break;
        case 'o': digits(longs >= 2 ? args.next64() : args.next32(), 8, false); break;
        case 'x':
        case 'X': {
            const uint64_t v = longs >= 2 ? args.next64() : args.next32();
            if (alternate && v != 0) prefix = widen(kind == 'x' ? "0x" : "0X");
            digits(v, 16, kind == 'X');
            break;
        }
        case 'p': prefix = widen("0x"); precision = 8; digits(args.next32(), 16, false); break;
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': {
            if (!user) { out.append(format, begin, i - begin); continue; }
            const double v = std::bit_cast<double>(args.next64());
            const char spec[] = {'%', alternate ? '#' : '.', alternate ? '.' : '*', alternate ? '*' : static_cast<char>(kind),
                                 alternate ? static_cast<char>(kind) : '\0', '\0'};
            char buffer[512];
            const int shown = std::min(precision < 0 ? 6 : precision, 100);
            const int n = std::snprintf(buffer, sizeof(buffer), spec, shown, v);
            std::string s(buffer, static_cast<size_t>(std::clamp(n, 0, static_cast<int>(sizeof(buffer)) - 1)));
            if (!s.empty() && s[0] == '-') { prefix = widen("-"); s.erase(0, 1); }
            else prefix = widen(plus ? "+" : (space ? " " : ""));
            text = widen(s);
            exact = true;
            break;
        }
        default: out.append(format, begin, i - begin); continue; // not a conversion this printf knows
        }
        const size_t length = prefix.size() + text.size();
        const size_t pad = length < static_cast<size_t>(width) ? static_cast<size_t>(width) - length : 0u;
        const String spaces(pad, static_cast<Char>(' ')), zeros(pad, static_cast<Char>('0'));
        if (left) out += prefix + text + spaces;
        else if (zero && numeric && (precision < 0 || exact)) out += prefix + zeros + text;
        else out += spaces + prefix + text;
    }
    return out;
}

} // namespace anypsp::prx

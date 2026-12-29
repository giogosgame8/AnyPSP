#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>
#include <initializer_list>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anypsp {

class GuestMemory;
using GuestFunc = void (*)(CpuContext* ctx);

/// Tells whether code in memory is still what a function was recompiled from.
inline uint64_t code_checksum(std::span<const uint8_t> code) {
    uint64_t sum = code.size();
    for (size_t i = 0; i + 4u <= code.size(); i += 4u) {
        const uint32_t word = uint32_t{code[i]} | uint32_t{code[i + 1u]} << 8 | uint32_t{code[i + 2u]} << 16 |
                              uint32_t{code[i + 3u]} << 24;
        sum = (sum ^ word) * 0x9E3779B97F4A7C15u;
        sum ^= sum >> 32;
    }
    return sum;
}

class DispatchTable {
public:
    void register_function(uint32_t guest_addr, GuestFunc fn);
    GuestFunc lookup(uint32_t guest_addr) const;
    void remove_function(uint32_t guest_addr) { table_.erase(guest_addr); }

    /// Registers a function together with the checksum of the `size` bytes of code it was made from.
    void register_code(uint32_t guest_addr, uint32_t size, uint64_t checksum, GuestFunc fn);
    /// Looks for functions whose code the program has replaced, as games do that load parts of
    /// their code over others. The new code runs in the interpreter until the old one is back.
    void check_code(const GuestMemory& mem, uint32_t start = 0, uint32_t size = UINT32_MAX);
    /// Forgets the recompiled functions of a module that leaves memory.
    void remove_code(uint32_t start, uint32_t size);
    size_t size() const { return table_.size(); }

    /// Functions that loaded guest modules offer to each other.
    void register_export(std::string_view library, uint32_t nid, uint32_t guest_addr);
    void remove_export(std::string_view library, uint32_t nid, uint32_t guest_addr);
    /// Address of a guest module's function, or nothing.
    const uint32_t* find_export(std::string_view library, uint32_t nid) const;

    /// Calls of code that was not recompiled, by address.
    void count_interpreted(uint32_t guest_addr) { ++interpreted_[guest_addr]; }
    const std::unordered_map<uint32_t, uint64_t>& interpreted() const { return interpreted_; }

private:
    std::unordered_map<uint32_t, uint64_t> interpreted_;
    struct Code {
        uint32_t address, size;
        uint64_t checksum;
        GuestFunc function;
        bool replaced;
    };
    std::vector<Code> code_;
    std::unordered_map<uint32_t, GuestFunc> table_;
    std::map<std::pair<std::string, uint32_t>, uint32_t> exports_;
};

/// Dispatches execution to a compiled guest function, or falls back to the
/// Allegrex interpreter (unless ctx->strict_mode is enabled).
void dispatch(CpuContext* ctx, uint32_t guest_addr);

/// Whether check_code has found any replaced code.
inline bool code_replaced = false;

/// Called at the start of recompiled functions, which also call each other directly. Runs the
/// new code and returns true when that of the function has been replaced.
bool run_replaced_code(CpuContext* ctx, uint32_t guest_addr);

/// A program's longjmp. It leaves the native functions that recompiled ones have become, up to
/// the one that called setjmp, which goes on where that call returned.
struct GuestLongjmp : std::runtime_error {
    GuestLongjmp(uint32_t pc, uint32_t sp)
        : std::runtime_error("longjmp into a function that is not running"), pc(pc), sp(sp) {}
    uint32_t pc, sp;
};

/// The last instruction of a program's longjmp, which has restored the registers.
[[noreturn]] void guest_longjmp(CpuContext* ctx, uint32_t pc);

/// Whether a jump ends in the running call of a function that was entered with `entry_sp` and
/// has the return addresses `targets` of setjmp. Calls that came later have smaller ones.
bool is_longjmp_target(const GuestLongjmp& jump, uint32_t entry_sp, std::initializer_list<uint32_t> targets);

/// Calls an imported function that AnyPSP does not provide itself: that of a loaded guest
/// module, or, when nothing offers the library, nothing at all with the error the PSP returns.
/// Reports a function that is missing from a library AnyPSP does know.
void call_guest_import(CpuContext* ctx, const char* library, uint32_t nid);

/// Called now and then from recompiled loops, so that a program waiting in a loop is
/// still interrupted by timers, vblanks and threads of higher priority.
using PollHandler = void (*)(CpuContext* ctx);
void set_poll_handler(PollHandler handler);
void run_poll_handler(CpuContext* ctx);

inline void poll(CpuContext* ctx) {
    if (--ctx->poll_budget < 0) [[unlikely]] run_poll_handler(ctx);
}

/// A jump from one recompiled function to another, which returns to the caller of the first. The
/// first function returns after this, and call() or dispatch() goes on at the target, because a
/// loop that extends over several functions would otherwise fill the native stack.
inline void jump(CpuContext* ctx, uint32_t guest_addr) {
    poll(ctx);
    if (guest_addr != 0u) [[likely]] ctx->jump_target = guest_addr;
    else dispatch(ctx, guest_addr); // reports it
}

/// Calls a recompiled function, and those it jumps to.
inline void call(CpuContext* ctx, GuestFunc function) {
    function(ctx);
    if (ctx->jump_target != 0u) [[unlikely]] dispatch(ctx, std::exchange(ctx->jump_target, 0u));
}

} // namespace anypsp

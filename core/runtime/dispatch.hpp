#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>
#include <initializer_list>
#include <span>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anypsp {

class CodeRecorder;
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
    /// There may be several for one address, of which check_code picks the one whose code is in memory.
    /// `*replaced` tells callers that know the function whether that is another one. `loaded` is false
    /// for code that the program reads into memory later.
    void register_code(uint32_t guest_addr, uint32_t size, uint64_t checksum, GuestFunc fn, bool* replaced = nullptr,
                       bool loaded = true);
    /// Looks for functions whose code the program has replaced, as games do that load parts of
    /// their code over others. New code that was not recompiled runs in the interpreter.
    void check_code(const GuestMemory& mem, uint32_t start = 0, uint32_t size = UINT32_MAX);
    /// The same for one line of the instruction cache. Programs that change their own code say so line by line, some
    /// for every picture.
    void check_line(const GuestMemory& mem, uint32_t address);
    /// Whether functions were recompiled from this place in memory.
    bool has_code(uint32_t start, uint32_t size) const;
    /// Forgets the recompiled functions of a module that leaves memory.
    void remove_code(uint32_t start, uint32_t size);
    size_t size() const { return table_.size(); }

    /// Functions that loaded guest modules offer to each other.
    void register_export(std::string_view library, uint32_t nid, uint32_t guest_addr);
    void remove_export(std::string_view library, uint32_t nid, uint32_t guest_addr);
    /// Address of a guest module's function, or nothing.
    /// For firmware on top of drivers that are not all known: reports a missing function once, and answers 0.
    void go_on_without_missing() { go_on_ = true; }
    /// Returns whether the program goes on without this function.
    bool do_without(const CpuContext& ctx, const char* library, uint32_t nid);
    /// Writes a function that is missing to the log, once.
    void note_missing(const CpuContext& ctx, const char* library, uint32_t nid);
    const uint32_t* find_export(std::string_view library, uint32_t nid) const;

    /// Calls of code that was not recompiled, by address.
    void count_interpreted(uint32_t guest_addr);
    const std::unordered_map<uint32_t, uint64_t>& interpreted() const { return interpreted_; }

    /// Saves the code that is interpreted.
    void set_recorder(CodeRecorder* recorder) { recorder_ = recorder; }
    CodeRecorder* recorder() const { return recorder_; }

private:
    CodeRecorder* recorder_ = nullptr;
    std::unordered_map<uint32_t, uint64_t> interpreted_;
    struct Code {
        uint32_t address, size;
        uint64_t checksum;
        GuestFunc function;
        bool* flag;
        bool replaced;
    };
    static void set_replaced(Code& code, bool replaced);
    /// Compares this function with memory. True when it has come back and has to be registered again.
    bool has_come_back(Code& code, const GuestMemory& mem);
    std::vector<Code> code_;
    static constexpr uint32_t kPageSize = 4096;
    std::unordered_map<uint32_t, std::vector<uint32_t>> pages_; ///< which of code_ are in each page, empty until needed
    std::unordered_map<uint32_t, GuestFunc> table_;
    std::map<std::pair<std::string, uint32_t>, uint32_t> exports_;
    bool go_on_ = false;
    std::set<std::pair<std::string, uint32_t>> missing_;
};

/// Dispatches execution to a compiled guest function, or falls back to the
/// Allegrex interpreter (unless ctx->strict_mode is enabled).
void dispatch(CpuContext* ctx, uint32_t guest_addr);

/// The same for a function that was called earlier and has to return to `back`, or 0 when that is not known. Functions
/// can return with another register than $ra, which only this tells from a jump.
void dispatch(CpuContext* ctx, uint32_t guest_addr, uint32_t back);

/// The CPU's `cache` instruction. Only what it does to code matters here: memory never differs from the data cache.
void run_cache_instruction(CpuContext* ctx, uint32_t operation, uint32_t address);

/// Called at the start of a recompiled function when its code has been replaced: functions also call
/// each other directly. Runs the new code.
void run_replaced_code(CpuContext* ctx, uint32_t guest_addr);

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
bool is_longjmp_target(const GuestLongjmp& jump, uint32_t entry_sp, std::span<const uint32_t> targets);

/// A running call of a function with the return addresses `targets` of setjmp. Tasks that share a
/// thread find the native stack that they have to go back to by it.
class LongjmpFrame {
public:
    LongjmpFrame(CpuContext* ctx, std::initializer_list<uint32_t> targets);
    ~LongjmpFrame();
    LongjmpFrame(const LongjmpFrame&) = delete;
    LongjmpFrame& operator=(const LongjmpFrame&) = delete;

    bool catches(const GuestLongjmp& jump) const { return is_longjmp_target(jump, entry_sp_, targets_); }
    uint32_t entry_sp() const { return entry_sp_; }

private:
    CpuContext* ctx_;
    uint32_t entry_sp_;
    std::vector<uint32_t> targets_;
};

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
    const uint32_t back = ctx->r[31];
    function(ctx);
    if (ctx->jump_target == 0u) [[likely]] return;
    const uint32_t target = std::exchange(ctx->jump_target, 0u);
    if (target != back) dispatch(ctx, target, back); // else it was a return
}

} // namespace anypsp

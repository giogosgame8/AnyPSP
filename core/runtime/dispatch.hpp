#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace anypsp {

using GuestFunc = void (*)(CpuContext* ctx);

class DispatchTable {
public:
    void register_function(uint32_t guest_addr, GuestFunc fn);
    GuestFunc lookup(uint32_t guest_addr) const;
    void remove_function(uint32_t guest_addr) { table_.erase(guest_addr); }
    size_t size() const { return table_.size(); }

    /// Functions that loaded guest modules offer to each other.
    void register_export(std::string_view library, uint32_t nid, uint32_t guest_addr);
    void remove_export(std::string_view library, uint32_t nid, uint32_t guest_addr);
    /// Address of a guest module's function, or nothing.
    const uint32_t* find_export(std::string_view library, uint32_t nid) const;

private:
    std::unordered_map<uint32_t, GuestFunc> table_;
    std::map<std::pair<std::string, uint32_t>, uint32_t> exports_;
};

/// Dispatches execution to a compiled guest function, or falls back to the
/// Allegrex interpreter (unless ctx->strict_mode is enabled).
void dispatch(CpuContext* ctx, uint32_t guest_addr);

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

} // namespace anypsp

#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>
#include <unordered_map>

namespace anypsp {

using GuestFunc = void (*)(CpuContext* ctx);

class DispatchTable {
public:
    void register_function(uint32_t guest_addr, GuestFunc fn);
    GuestFunc lookup(uint32_t guest_addr) const;
    size_t size() const { return table_.size(); }

private:
    std::unordered_map<uint32_t, GuestFunc> table_;
};

/// Dispatches execution to a compiled guest function, or falls back to the
/// Allegrex interpreter (unless ctx->strict_mode is enabled).
void dispatch(CpuContext* ctx, uint32_t guest_addr);

/// Called now and then from recompiled loops, so that a program waiting in a loop is
/// still interrupted by timers, vblanks and threads of higher priority.
using PollHandler = void (*)(CpuContext* ctx);
void set_poll_handler(PollHandler handler);
void run_poll_handler(CpuContext* ctx);

inline void poll(CpuContext* ctx) {
    if (--ctx->poll_budget < 0) [[unlikely]] run_poll_handler(ctx);
}

} // namespace anypsp

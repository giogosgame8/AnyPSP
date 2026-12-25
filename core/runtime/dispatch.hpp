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

} // namespace anypsp

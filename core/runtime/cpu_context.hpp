#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace anypsp::nid {
class NidRegistry;
} // namespace anypsp::nid

namespace anypsp {

/// The interrupt enable flag that mfic/mtic and sceKernelCpuSuspendIntr share.
inline bool g_interrupts_enabled = true;

class GuestMemory;
class DispatchTable;
class DiagnosticsReporter;

/// VFPU control registers (128-143). The prefixes apply to the next vector
/// instruction, which resets them to these default values.
struct VfpuControl {
    static constexpr uint32_t kDefaultSwizzle = 0xE4u; // x, y, z, w

    uint32_t pfxs = kDefaultSwizzle;
    uint32_t pfxt = kDefaultSwizzle;
    uint32_t pfxd = 0;
    uint32_t cc = 0x3Fu;
    uint32_t inf4 = 0;
    std::array<uint32_t, 8> rcx{0x3F800001u, 0x3F800002u, 0x3F800004u, 0x3F800008u,
                                0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u};
};

struct CpuContext {
    std::array<uint32_t, 32> r{}; // GPRs ($zero .. $ra)
    uint32_t hi = 0;
    uint32_t lo = 0;
    uint32_t pc = 0;
    bool ll_bit = false;

    std::array<float, 32> f{};    // Single-precision FPU (COP1)
    uint32_t fcr31 = 0;

    std::array<float, 128> vf{};  // VFPU 8 matrices, see vfpu.hpp for the layout
    VfpuControl vfpu;

    std::vector<uint32_t> call_stack;
    uint64_t instructions_executed = 0;
    uint32_t jump_target = 0; // see jump() in dispatch.hpp
    int32_t poll_budget = 0; // loop iterations until the kernel looks at its timers
    bool strict_mode = false;
    bool halted = false;

    GuestMemory* mem = nullptr;
    nid::NidRegistry* nids = nullptr;
    DispatchTable* dispatch_table = nullptr;
    DiagnosticsReporter* diagnostics = nullptr;

    void report_missing_nid(const std::string& module, uint32_t nid,
                            const std::string& symbol_hint);
};

} // namespace anypsp

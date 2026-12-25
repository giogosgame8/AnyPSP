#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace anypsp::nid {
class NidRegistry;
} // namespace anypsp::nid

namespace anypsp {

class GuestMemory;
class DispatchTable;
class DiagnosticsReporter;

struct VfpuPrefixState {
    uint32_t pfxs = 0;
    uint32_t pfxt = 0;
    uint32_t pfxd = 0;
    bool pfxs_active = false;
    bool pfxt_active = false;
    bool pfxd_active = false;
};

struct CpuContext {
    std::array<uint32_t, 32> r{}; // GPRs ($zero .. $ra)
    uint32_t hi = 0;
    uint32_t lo = 0;
    uint32_t pc = 0;
    bool ll_bit = false;

    std::array<float, 32> f{};    // Single-precision FPU (COP1)
    uint32_t fcr31 = 0;

    std::array<float, 128> vf{};  // VFPU 8 matrices x 4x4
    VfpuPrefixState vpf;

    std::vector<uint32_t> call_stack;
    uint64_t instructions_executed = 0;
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

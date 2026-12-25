#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>
#include <string>

namespace anypsp {

struct DiagnosticReport {
    std::string status = "ok";
    std::string error_kind;
    std::string message;
    std::string module;
    uint32_t nid = 0;
    std::string symbol_hint;
    uint32_t pc = 0;
    uint32_t ra = 0;
    uint32_t sp = 0;
    uint32_t v0 = 0;
    uint32_t a0 = 0;
    uint32_t a1 = 0;
    std::vector<uint32_t> call_stack;
    uint64_t executed_instructions = 0;
    uint32_t missing_nids = 0;
    uint32_t unknown_instructions = 0;
    uint32_t indirect_jump_misses = 0;
};

class DiagnosticsReporter {
public:
    void record_missing_nid(const CpuContext& ctx, const std::string& module, uint32_t nid,
                            const std::string& symbol_hint, const std::string& message);
    void record_error(const CpuContext& ctx, const std::string& kind, const std::string& message);

    const DiagnosticReport& report() const { return report_; }
    std::string to_json() const;
    void write_json_file(const std::string& path) const;

private:
    DiagnosticReport report_;
};

} // namespace anypsp

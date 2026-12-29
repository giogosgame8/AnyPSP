#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace anypsp {

/// A program called a system function that AnyPSP does not have.
class MissingNidError : public std::runtime_error {
public:
    MissingNidError(const std::string& message, std::string library, uint32_t id, std::string hint)
        : std::runtime_error(message), module(std::move(library)), nid(id), symbol_hint(std::move(hint)) {}

    std::string module;
    uint32_t nid;
    std::string symbol_hint;
};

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

    /// Records why a program stopped.
    void record_exception(const CpuContext& ctx, const std::exception& error);

    const DiagnosticReport& report() const { return report_; }
    std::string to_json() const;
    void write_json_file(const std::string& path) const;

private:
    DiagnosticReport report_;
};

} // namespace anypsp

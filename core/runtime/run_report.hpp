#pragma once

#include "runtime/diagnostics.hpp"

#include <cstdint>
#include <exception>
#include <optional>
#include <string>

namespace anypsp::nid {
class NidRegistry;
}

namespace anypsp {

class DispatchTable;
struct CpuContext;

/// Counts a graphics command that asks for something the renderer does not do.
void count_ignored_ge_command(uint8_t command);

/// Writes what a program used when it ends: the system functions it called, and the addresses
/// of code that was not recompiled, the graphics commands that were ignored, and the error that
/// ended it. `tools/run_report.py` tells which of the functions are
/// stubs, and `anypsp-recomp --entries` recompiles the missing code.
class RunReport {
public:
    /// `path` may be empty for no report.
    RunReport(std::string path, const nid::NidRegistry& nids, const DispatchTable& dispatch);
    ~RunReport();
    RunReport(const RunReport&) = delete;
    RunReport& operator=(const RunReport&) = delete;

    std::string to_json() const;

    /// The program stopped with an error, which goes into the report as docs/dev/DIAGNOSTICS.md describes.
    void set_error(const CpuContext& ctx, const std::exception& error) { error_.emplace().record_exception(ctx, error); }

private:
    void write();

    std::string path_;
    const nid::NidRegistry& nids_;
    const DispatchTable& dispatch_;
    std::optional<DiagnosticsReporter> error_;
};

} // namespace anypsp

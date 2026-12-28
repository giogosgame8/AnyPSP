#pragma once

#include <string>

namespace anypsp::nid {
class NidRegistry;
}

namespace anypsp {

class DispatchTable;

/// Writes what a program used when it ends: the system functions it called, and the addresses
/// of code that was not recompiled. `tools/run_report.py` tells which of the functions are
/// stubs, and `anypsp-recomp --entries` recompiles the missing code.
class RunReport {
public:
    /// `path` may be empty for no report.
    RunReport(std::string path, const nid::NidRegistry& nids, const DispatchTable& dispatch);
    ~RunReport();
    RunReport(const RunReport&) = delete;
    RunReport& operator=(const RunReport&) = delete;

    std::string to_json() const;

private:
    void write();

    std::string path_;
    const nid::NidRegistry& nids_;
    const DispatchTable& dispatch_;
};

} // namespace anypsp

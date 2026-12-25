#include "runtime/cpu_context.hpp"
#include "runtime/diagnostics.hpp"

#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace anypsp {

void CpuContext::report_missing_nid(const std::string& module, uint32_t nid,
                                    const std::string& symbol_hint) {
    std::ostringstream oss;
    oss << "Unimplemented NID 0x" << std::hex << std::uppercase << std::setw(8)
        << std::setfill('0') << nid << " in module '" << module << "'";
    if (!symbol_hint.empty()) {
        oss << " (" << symbol_hint << ")";
    }
    if (diagnostics) {
        diagnostics->record_missing_nid(*this, module, nid, symbol_hint, oss.str());
    }
    throw std::runtime_error(oss.str());
}

} // namespace anypsp

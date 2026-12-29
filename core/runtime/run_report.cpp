#include "runtime/run_report.hpp"

#include "libs/nid/nid_registry.hpp"
#include "runtime/dispatch.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <utility>
#include <vector>

namespace anypsp {
namespace {

RunReport* g_open_report = nullptr;
std::array<uint64_t, 256> g_ignored_ge_commands{};

std::string hex(uint32_t value) {
    std::ostringstream out;
    out << "\"0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << value << '"';
    return out.str();
}

} // namespace

void count_ignored_ge_command(uint8_t command) { ++g_ignored_ge_commands[command]; }

RunReport::RunReport(std::string path, const nid::NidRegistry& nids, const DispatchTable& dispatch)
    : path_(std::move(path)), nids_(nids), dispatch_(dispatch) {
    if (path_.empty()) return;
    // Programs also end inside of std::exit, which destroys no local variables.
    static const bool registered = std::atexit([] {
        if (g_open_report) g_open_report->write();
    }) == 0;
    (void)registered;
    g_open_report = this;
}

RunReport::~RunReport() {
    if (g_open_report == this) write();
}

void RunReport::set_error(const CpuContext& ctx, const std::exception& error) {
    DiagnosticsReporter& reporter = error_.emplace();
    if (const auto* const missing = dynamic_cast<const MissingNidError*>(&error); missing && missing->symbol_hint.empty()) {
        for (const auto& entry : nids_.entries()) {
            if (entry.nid != missing->nid || entry.library != missing->module) continue;
            return reporter.record_missing_nid(ctx, missing->module, missing->nid, entry.name, error.what());
        }
    }
    reporter.record_exception(ctx, error);
}

std::string RunReport::to_json() const {
    std::vector<const nid::NidEntry*> called;
    for (const auto& entry : nids_.entries()) {
        if (entry.calls != 0u) called.push_back(&entry);
    }
    std::sort(called.begin(), called.end(), [](const auto* a, const auto* b) { return a->calls > b->calls; });
    std::ostringstream out;
    if (error_) {
        std::string error = error_->to_json();
        error.resize(error.rfind("\n}"));
        out << error << ",\n";
    } else {
        out << "{\n  \"status\": \"ok\",\n";
    }
    out << "  \"functions\": [";
    const char* separator = "\n";
    for (const auto* entry : called) {
        out << separator << "    {\"library\": \"" << entry->library << "\", \"nid\": " << hex(entry->nid)
            << ", \"name\": \"" << entry->name << "\", \"calls\": " << entry->calls << '}';
        separator = ",\n";
    }
    out << "\n  ],\n  \"interpreted\": [";
    separator = "\n";
    const auto& interpreted = dispatch_.interpreted();
    for (const auto& [address, count] : std::map<uint32_t, uint64_t>(interpreted.begin(), interpreted.end())) {
        out << separator << "    {\"address\": " << hex(address) << ", \"calls\": " << count << '}';
        separator = ",\n";
    }
    out << "\n  ],\n  \"ignored_ge_commands\": [";
    separator = "\n";
    for (size_t command = 0; command < g_ignored_ge_commands.size(); ++command) {
        if (g_ignored_ge_commands[command] == 0u) continue;
        out << separator << "    {\"command\": " << command << ", \"count\": " << g_ignored_ge_commands[command] << '}';
        separator = ",\n";
    }
    out << "\n  ]\n}\n";
    return out.str();
}

void RunReport::write() {
    g_open_report = nullptr;
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    file << to_json();
    if (!file) std::cerr << "[AnyPSP] Cannot write the report " << path_ << "\n";
}

} // namespace anypsp

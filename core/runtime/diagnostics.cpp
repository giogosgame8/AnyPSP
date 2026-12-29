#include "runtime/diagnostics.hpp"

#include "runtime/guest_memory.hpp"

#include <chrono>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace anypsp {
namespace {

std::string hex32(uint32_t v) {
    std::ostringstream oss;
    oss << "0x" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << v;
    return oss.str();
}

std::string escape_json(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c == '\n') { out += "\\n"; continue; }
        if (c == '\r') { out += "\\r"; continue; }
        if (c == '\t') { out += "\\t"; continue; }
        out.push_back(c);
    }
    return out;
}

std::string iso_timestamp_utc() {
    using namespace std::chrono;
    const auto now = system_clock::now();
    const auto t = system_clock::to_time_t(now);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &t);
#else
    gmtime_r(&t, &utc);
#endif
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buf);
}

void capture_ctx(DiagnosticReport& r, const CpuContext& ctx) {
    r.status = "stopped";
    r.pc = ctx.pc;
    r.ra = ctx.r[31];
    r.sp = ctx.r[29];
    r.v0 = ctx.r[2];
    r.a0 = ctx.r[4];
    r.a1 = ctx.r[5];
    r.call_stack = ctx.call_stack;
    r.executed_instructions = ctx.instructions_executed;
}

} // namespace

void DiagnosticsReporter::record_missing_nid(const CpuContext& ctx, const std::string& module,
                                             uint32_t nid, const std::string& symbol_hint,
                                             const std::string& message) {
    capture_ctx(report_, ctx);
    report_.error_kind = "missing_nid";
    report_.message = message;
    report_.module = module;
    report_.nid = nid;
    report_.symbol_hint = symbol_hint;
    ++report_.missing_nids;
}

void DiagnosticsReporter::record_error(const CpuContext& ctx, const std::string& kind,
                                       const std::string& message) {
    capture_ctx(report_, ctx);
    report_.error_kind = kind;
    report_.message = message;
    if (kind == "unknown_instruction") ++report_.unknown_instructions;
    if (kind == "indirect_jump_miss") ++report_.indirect_jump_misses;
}

void DiagnosticsReporter::record_exception(const CpuContext& ctx, const std::exception& error) {
    if (const auto* missing = dynamic_cast<const MissingNidError*>(&error)) {
        record_missing_nid(ctx, missing->module, missing->nid, missing->symbol_hint, error.what());
    } else {
        const bool memory = dynamic_cast<const MemoryAccessError*>(&error) != nullptr;
        record_error(ctx, memory ? "bad_memory_access" : "runtime_exception", error.what());
    }
}

std::string DiagnosticsReporter::to_json() const {
    std::ostringstream oss;
    oss << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"timestamp\": \"" << iso_timestamp_utc() << "\",\n"
        << "  \"status\": \"" << escape_json(report_.status) << "\",\n"
        << "  \"error\": {\n"
        << "    \"kind\": \"" << escape_json(report_.error_kind) << "\",\n"
        << "    \"message\": \"" << escape_json(report_.message) << "\",\n"
        << "    \"module\": \"" << escape_json(report_.module) << "\",\n"
        << "    \"nid\": \"" << hex32(report_.nid) << "\",\n"
        << "    \"symbol_hint\": \"" << escape_json(report_.symbol_hint) << "\"\n"
        << "  },\n"
        << "  \"guest\": {\n"
        << "    \"pc\": \"" << hex32(report_.pc) << "\",\n"
        << "    \"ra\": \"" << hex32(report_.ra) << "\",\n"
        << "    \"sp\": \"" << hex32(report_.sp) << "\",\n"
        << "    \"call_stack\": [";
    for (size_t i = 0; i < report_.call_stack.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << "\"" << hex32(report_.call_stack[i]) << "\"";
    }
    oss << "],\n"
        << "    \"registers\": {\n"
        << "      \"zero\": \"0x00000000\",\n"
        << "      \"a0\": \"" << hex32(report_.a0) << "\",\n"
        << "      \"a1\": \"" << hex32(report_.a1) << "\",\n"
        << "      \"v0\": \"" << hex32(report_.v0) << "\",\n"
        << "      \"sp\": \"" << hex32(report_.sp) << "\",\n"
        << "      \"ra\": \"" << hex32(report_.ra) << "\"\n"
        << "    }\n"
        << "  },\n"
        << "  \"stats\": {\n"
        << "    \"executed_instructions\": " << report_.executed_instructions << ",\n"
        << "    \"missing_nids\": " << report_.missing_nids << ",\n"
        << "    \"unknown_instructions\": " << report_.unknown_instructions << ",\n"
        << "    \"indirect_jump_misses\": " << report_.indirect_jump_misses << "\n"
        << "  }\n"
        << "}\n";
    return oss.str();
}

void DiagnosticsReporter::write_json_file(const std::string& path) const {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    ofs << to_json();
}

} // namespace anypsp

// Writes down the calls that a program makes, to find out why it stops or waits.

#include "libs/nid/nid_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <utility>

namespace anypsp::nid {

namespace {

// Handlers only get the context, so each entry needs a function of its own that knows its number.
constexpr size_t kMaxTraced = 24576;

struct FileCloser {
    void operator()(std::FILE* file) const { std::fclose(file); }
};

struct Trace {
    std::unique_ptr<std::FILE, FileCloser> file;
    std::vector<std::pair<std::string, NidHandler>> calls;
    uint64_t lines = 0;
    uint32_t watched = 0, last_value = 0; // an address, and what was there
};

Trace& trace() {
    static Trace instance;
    return instance;
}

/// The text at an address, or nothing when it does not look like text.
std::string text_at(const CpuContext& ctx, uint32_t address) {
    if (!ctx.mem || address < 0x08000000u || address >= 0x09FFFF00u) return {};
    std::string text = ctx.mem->read_cstr(address, 100);
    const bool readable = text.size() >= 3u && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= ' ' && c <= '~') || c == '\n' || c == '\t';
    });
    if (!readable) return {};
    std::replace(text.begin(), text.end(), '\n', ' ');
    return text;
}

/// Tells when the watched word has changed, so that one can see what overwrote it.
void check_watched(Trace& t, const CpuContext& ctx, const char* when) {
    if (t.watched == 0u || !ctx.mem) return;
    const uint32_t value = ctx.mem->read_u32(t.watched);
    if (value == t.last_value) return;
    std::fprintf(t.file.get(), "\n*** %08X changed from %X to %X %s", t.watched, t.last_value, value, when);
    t.last_value = value;
}

template <class Call> void write_call(CpuContext* ctx, const std::string& name, const Call& call) {
    Trace& t = trace();
    std::FILE* const file = t.file.get();
    check_watched(t, *ctx, "before this call:");
    const uint32_t caller = ctx->r[31];
    const uint64_t line = ++t.lines;
    std::fprintf(file, "\n%08X %s(", caller, name.c_str());
    for (size_t i = 4; i < 10; ++i) {
        std::fprintf(file, "%s%X", i == 4 ? "" : ", ", ctx->r[i]);
        const std::string text = text_at(*ctx, ctx->r[i]);
        if (!text.empty()) std::fprintf(file, " \"%s\"", text.c_str());
    }
    std::fputc(')', file);
    std::fflush(file); // the call may be the last one
    call();
    if (!t.file) return;
    // Other threads and callbacks may have made calls before this one returned.
    if (line != t.lines) std::fprintf(file, "\n%08X %s", caller, name.c_str());
    std::fprintf(file, " = %X", ctx->r[2]);
    check_watched(t, *ctx, "in this call");
    std::fflush(file);
}

void traced_call(size_t index, CpuContext* ctx) {
    const auto& [name, handler] = trace().calls[index];
    if (!trace().file) return handler(ctx);
    write_call(ctx, name, [&] { handler(ctx); });
}

template <size_t Index> void traced(CpuContext* ctx) { traced_call(Index, ctx); }

template <size_t... Indexes>
constexpr std::array<NidHandler, sizeof...(Indexes)> make_traced(std::index_sequence<Indexes...>) {
    return {&traced<Indexes>...};
}

} // namespace

void trace_module_call(CpuContext* ctx, const char* library, uint32_t nid, void (*call)(CpuContext*, uint32_t), uint32_t address) {
    constexpr uint32_t kUserMemory = 0x08800000u; // calls between modules of the program are its own business
    if (!trace().file || (address & 0x1FFFFFFFu) >= kUserMemory) return call(ctx, address);
    static std::map<std::pair<std::string, uint32_t>, std::string> names;
    std::string& name = names[{library, nid}];
    if (name.empty()) {
        for (const NidEntry& entry : ctx->nids->entries()) {
            if (entry.nid == nid && entry.library == library) name = entry.name;
        }
        if (name.empty()) name = std::string(library) + "?";
    }
    write_call(ctx, name, [&] { call(ctx, address); });
}

bool NidRegistry::trace_calls(const char* path, bool append) {
    static constexpr auto kTraced = make_traced(std::make_index_sequence<kMaxTraced>{});
    Trace& t = trace();
    t.file.reset(path ? std::fopen(path, append ? "a" : "w") : nullptr);
    if (!t.file) return false;
    t.calls.clear();
    if (const char* address = std::getenv("ANYPSP_WATCH")) {
        t.watched = static_cast<uint32_t>(std::strtoul(address, nullptr, 16)) & ~3u;
    }
    for (NidEntry& entry : entries_) {
        if (!entry.handler || !entry.implemented) continue;
        if (t.calls.size() == kMaxTraced) {
            std::fprintf(stderr, "[AnyPSP] Not all functions are logged: raise kMaxTraced\n");
            break;
        }
        t.calls.emplace_back(entry.name, entry.handler);
        entry.handler = kTraced[t.calls.size() - 1u];
    }
    return true;
}

} // namespace anypsp::nid

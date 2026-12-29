// Writes down the calls that a program makes, to find out why it stops or waits.

#include "libs/nid/nid_registry.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>

namespace anypsp::nid {

namespace {

// Handlers only get the context, so each entry needs a function of its own that knows its number.
constexpr size_t kMaxTraced = 12288;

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
    if (!ctx.mem || address < 0x08800000u || address >= 0x09FFFF00u) return {};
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

void traced_call(size_t index, CpuContext* ctx) {
    Trace& t = trace();
    const auto& [name, handler] = t.calls[index];
    std::FILE* const file = t.file.get();
    if (!file) return handler(ctx);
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
    handler(ctx);
    if (!t.file) return;
    // Other threads and callbacks may have made calls before this one returned.
    if (line != t.lines) std::fprintf(file, "\n%08X %s", caller, name.c_str());
    std::fprintf(file, " = %X", ctx->r[2]);
    check_watched(t, *ctx, "in this call");
    std::fflush(file);
}

template <size_t Index> void traced(CpuContext* ctx) { traced_call(Index, ctx); }

template <size_t... Indexes>
constexpr std::array<NidHandler, sizeof...(Indexes)> make_traced(std::index_sequence<Indexes...>) {
    return {&traced<Indexes>...};
}

} // namespace

bool NidRegistry::trace_calls(const char* path) {
    static constexpr auto kTraced = make_traced(std::make_index_sequence<kMaxTraced>{});
    Trace& t = trace();
    t.file.reset(path ? std::fopen(path, "w") : nullptr);
    if (!t.file) return false;
    t.calls.clear();
    if (const char* address = std::getenv("ANYPSP_WATCH")) {
        t.watched = static_cast<uint32_t>(std::strtoul(address, nullptr, 16)) & ~3u;
    }
    for (NidEntry& entry : entries_) {
        if (!entry.handler || !entry.implemented || t.calls.size() == kMaxTraced) continue;
        t.calls.emplace_back(entry.name, entry.handler);
        entry.handler = kTraced[t.calls.size() - 1u];
    }
    return true;
}

} // namespace anypsp::nid

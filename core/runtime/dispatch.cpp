#include "runtime/dispatch.hpp"
#include "runtime/code_recorder.hpp"
#include "runtime/diagnostics.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/guest_stacks.hpp"
#include "runtime/interpreter.hpp"
#include "libs/nid/nid_registry.hpp"

#include <cstdio>
#include <algorithm>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace anypsp {

void DispatchTable::register_function(uint32_t guest_addr, GuestFunc fn) {
    table_[guest_addr] = fn;
}

GuestFunc DispatchTable::lookup(uint32_t guest_addr) const {
    auto it = table_.find(guest_addr);
    return (it != table_.end()) ? it->second : nullptr;
}

void DispatchTable::set_replaced(Code& code, bool replaced) {
    code.replaced = replaced;
    if (code.flag) *code.flag = replaced;
}

void DispatchTable::register_code(uint32_t guest_addr, uint32_t size, uint64_t checksum, GuestFunc fn, bool* replaced,
                                  bool loaded) {
    if (loaded) register_function(guest_addr, fn);
    code_.push_back({guest_addr, size, checksum, fn, replaced, false});
    pages_.clear();
    set_replaced(code_.back(), !loaded);
}

bool DispatchTable::has_come_back(Code& code, const GuestMemory& mem) {
    const bool replaced = code_checksum({mem.host_ptr(code.address, code.size), code.size}) != code.checksum;
    if (replaced == code.replaced) return false;
    set_replaced(code, replaced);
    if (replaced && lookup(code.address) == code.function) remove_function(code.address);
    return !replaced;
}

void DispatchTable::check_line(const GuestMemory& mem, uint32_t address) {
    constexpr uint32_t kLine = 64;
    const uint32_t start = address & 0x1FFFFFFFu & ~(kLine - 1u);
    if (recorder_) recorder_->line_changed(start, kLine);
    if (pages_.empty()) {
        for (uint32_t i = 0; i < code_.size(); ++i) {
            const uint32_t first = code_[i].address & 0x1FFFFFFFu, last = first + std::max(code_[i].size, 1u) - 1u;
            for (uint32_t page = first / kPageSize; page <= last / kPageSize; ++page) pages_[page].push_back(i);
        }
    }
    const auto page = pages_.find(start / kPageSize);
    if (page == pages_.end()) return;
    std::vector<const Code*> back;
    for (const uint32_t i : page->second) {
        Code& code = code_[i];
        const uint32_t first = code.address & 0x1FFFFFFFu;
        if (first < start + kLine && first + code.size > start && has_come_back(code, mem)) back.push_back(&code);
    }
    for (const Code* code : back) register_function(code->address, code->function);
}

void DispatchTable::check_code(const GuestMemory& mem, uint32_t start, uint32_t size) {
    if (recorder_) recorder_->code_changed();
    start &= 0x1FFFFFFFu; // cached and uncached addresses are the same memory
    const uint64_t end = uint64_t{start} + size;
    std::vector<const Code*> back;
    for (auto& code : code_) {
        const uint32_t address = code.address & 0x1FFFFFFFu;
        if (address >= end || uint64_t{address} + code.size <= start) continue;
        if (has_come_back(code, mem)) back.push_back(&code);
    }
    for (const Code* code : back) register_function(code->address, code->function);
}

bool DispatchTable::has_code(uint32_t start, uint32_t size) const {
    start &= 0x1FFFFFFFu;
    return std::any_of(code_.begin(), code_.end(), [&](const Code& code) {
        const uint32_t address = code.address & 0x1FFFFFFFu;
        return address < start + size && start < address + code.size;
    });
}

void DispatchTable::remove_code(uint32_t start, uint32_t size) {
    pages_.clear();
    std::erase_if(code_, [&](Code& code) {
        if (code.address - start >= size) return false;
        set_replaced(code, true);
        remove_function(code.address);
        return true;
    });
}

void DispatchTable::count_interpreted(uint32_t guest_addr) {
    ++interpreted_[guest_addr];
    if (recorder_) recorder_->saw(guest_addr);
}

void DispatchTable::register_export(std::string_view library, uint32_t nid, uint32_t guest_addr) {
    exports_.emplace(std::pair{std::string(library), nid}, guest_addr);
}

void DispatchTable::remove_export(std::string_view library, uint32_t nid, uint32_t guest_addr) {
    const auto it = exports_.find({std::string(library), nid});
    if (it != exports_.end() && it->second == guest_addr) exports_.erase(it);
}

const uint32_t* DispatchTable::find_export(std::string_view library, uint32_t nid) const {
    const auto it = exports_.find({std::string(library), nid});
    return it == exports_.end() ? nullptr : &it->second;
}

bool DispatchTable::do_without(const CpuContext& ctx, const char* library, uint32_t nid) {
    if (go_on_) note_missing(ctx, library, nid);
    return go_on_;
}

void DispatchTable::note_missing(const CpuContext& ctx, const char* library, uint32_t nid) {
    if (!missing_.emplace(library, nid).second) return;
    std::fprintf(stderr, "[AnyPSP] Missing: %s_%08X(%X, %X, %X, %X)\n", library, nid, ctx.r[4], ctx.r[5], ctx.r[6], ctx.r[7]);
}

void call_guest_import(CpuContext* ctx, const char* library, uint32_t nid) {
    if (ctx->dispatch_table) {
        if (const uint32_t* address = ctx->dispatch_table->find_export(library, nid)) {
            nid::trace_module_call(ctx, library, nid, &dispatch, *address);
            return;
        }
        if (ctx->dispatch_table->do_without(*ctx, library, nid)) {
            ctx->r[2] = 0;
            return;
        }
    }
    if (!ctx->nids || ctx->nids->lookup(library, nid)) { // the PSP has it, AnyPSP does not
        ctx->report_missing_nid(library, nid, "");
        return;
    }
    // A library whose module is not loaded, or a function that nobody knows. Programs on a PSP go on, too
    // (modules/unresolved of pspautotests).
    if (ctx->dispatch_table && ctx->nids->has_library(library)) ctx->dispatch_table->note_missing(*ctx, library, nid);
    constexpr uint32_t kLibraryNotFound = 0x8002013Au;
    ctx->r[2] = kLibraryNotFound;
}

namespace {
constexpr int32_t kPollInterval = 256;
PollHandler g_poll_handler = nullptr;
GuestStacksFinder g_stacks_finder = nullptr;

[[noreturn]] void report_missing_code(CpuContext* ctx, uint32_t guest_addr) {
    std::ostringstream oss;
    oss << "Indirect jump miss to uncompiled address 0x" << std::hex << std::uppercase << std::setw(8)
        << std::setfill('0') << guest_addr;
    if (ctx->diagnostics) ctx->diagnostics->record_error(*ctx, "indirect_jump_miss", oss.str());
    throw std::runtime_error(oss.str());
}

} // namespace

void set_poll_handler(PollHandler handler) { g_poll_handler = handler; }
void set_guest_stacks_finder(GuestStacksFinder finder) { g_stacks_finder = finder; }

void run_poll_handler(CpuContext* ctx) {
    ctx->poll_budget = kPollInterval;
    if (g_poll_handler) g_poll_handler(ctx);
}

void dispatch(CpuContext* ctx, uint32_t guest_addr) { dispatch(ctx, guest_addr, ctx ? ctx->r[31] & ~3u : 0u); }

void dispatch(CpuContext* ctx, uint32_t guest_addr, uint32_t back) {
    if (!ctx) {
        throw std::runtime_error("dispatch called with null CpuContext");
    }
    ctx->call_stack.push_back(guest_addr);
    struct CallStackGuard {
        std::vector<uint32_t>& stack;
        ~CallStackGuard() {
            if (!stack.empty()) stack.pop_back();
        }
    } guard{ctx->call_stack};

    for (;;) {
        ctx->pc = guest_addr;
        if (const GuestFunc fn = ctx->dispatch_table ? ctx->dispatch_table->lookup(guest_addr) : nullptr) {
            fn(ctx);
        } else {
            if (ctx->strict_mode) report_missing_code(ctx, guest_addr);
            if (ctx->dispatch_table) ctx->dispatch_table->count_interpreted(guest_addr);
            run_interpreter(ctx, guest_addr, UINT64_MAX, back); // until the code returns
        }
        if (ctx->jump_target == 0u) return;
        guest_addr = std::exchange(ctx->jump_target, 0u);
        if (guest_addr == back) return;
        if (!ctx->call_stack.empty()) ctx->call_stack.back() = guest_addr;
    }
}

void guest_longjmp(CpuContext* ctx, uint32_t pc) {
    ctx->pc = pc;
    if (GuestStacks* stacks = g_stacks_finder ? g_stacks_finder(ctx) : nullptr) stacks->jump(ctx, pc);
    throw GuestLongjmp(pc, ctx->r[29]);
}

bool is_longjmp_target(const GuestLongjmp& jump, uint32_t entry_sp, std::span<const uint32_t> targets) {
    return jump.sp < entry_sp && std::find(targets.begin(), targets.end(), jump.pc) != targets.end();
}

namespace {
GuestStacks* stacks_of(const CpuContext* ctx) { return g_stacks_finder ? g_stacks_finder(ctx) : nullptr; }
} // namespace

LongjmpFrame::LongjmpFrame(CpuContext* ctx, std::initializer_list<uint32_t> targets)
    : ctx_(ctx), entry_sp_(ctx->r[29]), targets_(targets) {
    if (GuestStacks* stacks = stacks_of(ctx_)) stacks->enter(*this);
}

LongjmpFrame::~LongjmpFrame() {
    if (GuestStacks* stacks = stacks_of(ctx_)) stacks->leave(*this);
}

void run_cache_instruction(CpuContext* ctx, uint32_t operation, uint32_t address) {
    constexpr uint32_t kForgetCode = 0x08; // of this address
    if (operation == kForgetCode && ctx->dispatch_table && ctx->mem) ctx->dispatch_table->check_line(*ctx->mem, address);
}

void run_replaced_code(CpuContext* ctx, uint32_t guest_addr) {
    if (!ctx->dispatch_table) throw std::runtime_error("Recompiled code was replaced without a dispatch table");
    dispatch(ctx, guest_addr, 0u); // perhaps in the middle of a function: $ra can be from a call in it
}

} // namespace anypsp

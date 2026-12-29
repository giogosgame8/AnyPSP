#include "runtime/guest_stacks.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"
#include <algorithm>
#include <stdexcept>

namespace anypsp {

namespace {

/// Whether a call comes right before `pc`, as before the place where setjmp returns.
bool follows_call(const CpuContext* ctx, uint32_t pc) {
    constexpr uint32_t kCallAndDelaySlot = 8, kJal = 3, kJalr = 9;
    const uint32_t code = ctx->mem->read_u32(pc - kCallAndDelaySlot);
    return code >> 26 == kJal || (code >> 26 == 0u && (code & 0x3Fu) == kJalr);
}

} // namespace

GuestStacks::Stack* GuestStacks::owner(uint32_t pc, uint32_t sp) const {
    Stack* best = nullptr;
    uint32_t closest = 0;
    const GuestLongjmp jump(pc, sp);
    for (size_t i = 0; i < stacks_.size(); ++i) {
        for (const LongjmpFrame* frame : i == current_ ? frames_ : stacks_[i]->frames) {
            if (!frame->catches(jump) || (best && frame->entry_sp() >= closest)) continue;
            best = stacks_[i].get();
            closest = frame->entry_sp();
        }
    }
    if (best) return best;
    // Interpreted code. Stacks grow down, so the closest top above belongs to it.
    for (const auto& stack : stacks_) {
        if (stack->top >= sp && (!best || stack->top < best->top)) best = stack.get();
    }
    return best;
}

void GuestStacks::switch_to(CpuContext* ctx, Stack& next) {
    Stack& self = dropped_ ? *dropped_ : *stacks_[current_];
    current_ = static_cast<size_t>(std::ranges::find_if(stacks_, [&](const auto& s) { return s.get() == &next; }) - stacks_.begin());
    self.calls = std::exchange(ctx->call_stack, std::move(next.calls));
    self.frames = std::exchange(frames_, std::move(next.frames));
    self.fiber = std::exchange(running_, std::move(next.fiber));
    Fiber::switch_to(*self.fiber, *running_);
    dropped_.reset(); // another one than this
    if (self.failure) std::rethrow_exception(std::exchange(self.failure, nullptr));
    const auto [pc, sp] = *std::exchange(self.go, std::nullopt);
    throw GuestLongjmp(pc, sp);
}

/// All of a new task.
void GuestStacks::run(CpuContext* ctx, uint32_t pc) {
    dropped_.reset();
    Stack& thread = *stacks_.front();
    try {
        // Its first function returns to wherever the program wants.
        for (; pc != 0u; pc = ctx->r[31]) dispatch(ctx, pc, 0u);
        throw std::runtime_error("A task of the program ended without a place to go on");
    } catch (...) { // also the end of the thread and of the program
        thread.failure = std::current_exception();
    }
    switch_to(ctx, thread);
}

void GuestStacks::jump(CpuContext* ctx, uint32_t pc) {
    const uint32_t sp = ctx->r[29];
    if (follows_call(ctx, pc)) {
        Stack* const target = owner(pc, sp);
        if (!target || target == stacks_[current_].get()) throw GuestLongjmp(pc, sp);
        target->go = {pc, sp};
        switch_to(ctx, *target);
    }
    // A new task may take over the stack of one that is over.
    for (size_t i = 1; i < stacks_.size(); ++i) {
        if (stacks_[i]->top != sp) continue;
        if (i == current_) dropped_ = std::move(stacks_[i]);
        stacks_.erase(stacks_.begin() + static_cast<std::ptrdiff_t>(i));
        if (i < current_) --current_;
        break;
    }
    auto& task = *stacks_.emplace_back(std::make_unique<Stack>());
    task.top = sp;
    task.fiber = std::make_unique<Fiber>([this, ctx, pc] { run(ctx, pc); });
    switch_to(ctx, task);
}

} // namespace anypsp

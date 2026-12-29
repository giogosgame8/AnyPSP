#pragma once

#include "runtime/fiber.hpp"
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace anypsp {

struct CpuContext;
class LongjmpFrame;

/// The stacks that a program switches between inside of one PSP thread, for tasks of its own. It
/// does so with longjmp: into a function for a new task, and to a setjmp for one that waits. Native
/// calls cannot be left and entered again like that, so every such stack gets a fiber of its own.
class GuestStacks {
public:
    /// `running` holds the fiber of the thread, and always the one that runs. `top` is $sp at the start.
    explicit GuestStacks(std::unique_ptr<Fiber>& running) : running_(running) { stacks_.push_back(std::make_unique<Stack>()); }
    void set_top(uint32_t top) { stacks_.front()->top = top; }

    void enter(const LongjmpFrame& frame) { frames_.push_back(&frame); }
    void leave(const LongjmpFrame& frame) { std::erase(frames_, &frame); }

    /// The end of a longjmp to `pc` with the new $sp in `ctx`.
    [[noreturn]] void jump(CpuContext* ctx, uint32_t pc);

private:
    struct Stack {
        uint32_t top = 0;
        std::unique_ptr<Fiber> fiber;                    // while it waits
        std::vector<uint32_t> calls;                     // CpuContext::call_stack, while it waits
        std::vector<const LongjmpFrame*> frames;         // while it waits
        std::optional<std::pair<uint32_t, uint32_t>> go; // where it goes on: address and $sp
        std::exception_ptr failure;
    };

    Stack* owner(uint32_t pc, uint32_t sp) const;
    [[noreturn]] void switch_to(CpuContext* ctx, Stack& next);
    void run(CpuContext* ctx, uint32_t pc);

    std::unique_ptr<Fiber>& running_;
    std::vector<std::unique_ptr<Stack>> stacks_; // the first one is that of the thread
    std::unique_ptr<Stack> dropped_;             // was still running when its successor took over
    std::vector<const LongjmpFrame*> frames_;    // of the stack that runs
    size_t current_ = 0;
};

/// Finds the stacks of the running thread, or nothing when `ctx` does not belong to one.
using GuestStacksFinder = GuestStacks* (*)(const CpuContext* ctx);
void set_guest_stacks_finder(GuestStacksFinder finder);

} // namespace anypsp

#pragma once

#include <cstddef>
#include <functional>
#include <memory>

namespace anypsp {

/// A host execution context with its own native stack. Guest threads run on one
/// fiber each so a blocking HLE call can suspend the recompiled C++ call chain
/// and resume it later. Fibers are cooperative: exactly one runs at a time, on a
/// single host thread.
class Fiber {
public:
    static constexpr size_t kDefaultStackSize = 1024 * 1024;

    /// Wraps the calling host thread so it can be switched away from and back to.
    static std::unique_ptr<Fiber> adopt_current();

    /// Creates a suspended fiber. `fn` must never return: it has to end by
    /// switching to another fiber.
    explicit Fiber(std::function<void()> fn, size_t stack_size = kDefaultStackSize);
    ~Fiber();

    Fiber(const Fiber&) = delete;
    Fiber& operator=(const Fiber&) = delete;

    /// Suspends `from` (which must be running) and resumes `to`.
    static void switch_to(Fiber& from, Fiber& to);

private:
    struct Impl;
    Fiber();
    std::unique_ptr<Impl> impl_;
};

} // namespace anypsp

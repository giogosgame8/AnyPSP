#include "runtime/fiber.hpp"

#include <cstdint>
#include <cstdlib>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <ucontext.h>
#endif

namespace anypsp {

struct Fiber::Impl {
    std::function<void()> fn;
#ifdef _WIN32
    void* handle = nullptr;
    bool adopted = false;
    bool converted = false;

    static void __stdcall entry(void* param) {
        static_cast<Impl*>(param)->fn();
        std::abort(); // fn must switch away instead of returning
    }
#else
    ucontext_t ctx{};
    std::unique_ptr<char[]> stack;

    // makecontext only passes ints, so the pointer travels in two halves.
    static void entry(unsigned hi, unsigned lo) {
        const auto bits = (static_cast<uint64_t>(hi) << 32) | lo;
        reinterpret_cast<Impl*>(static_cast<uintptr_t>(bits))->fn();
        std::abort(); // fn must switch away instead of returning
    }
#endif
};

Fiber::Fiber() : impl_(std::make_unique<Impl>()) {}

std::unique_ptr<Fiber> Fiber::adopt_current() {
    std::unique_ptr<Fiber> fiber(new Fiber());
#ifdef _WIN32
    fiber->impl_->adopted = true;
    if (IsThreadAFiber()) {
        fiber->impl_->handle = GetCurrentFiber();
    } else {
        fiber->impl_->handle = ConvertThreadToFiber(nullptr);
        fiber->impl_->converted = true;
    }
    if (!fiber->impl_->handle) throw std::runtime_error("ConvertThreadToFiber failed");
#endif
    return fiber;
}

Fiber::Fiber(std::function<void()> fn, size_t stack_size) : Fiber() {
    impl_->fn = std::move(fn);
#ifdef _WIN32
    impl_->handle = CreateFiberEx(64 * 1024, stack_size, 0, &Impl::entry, impl_.get());
    if (!impl_->handle) throw std::runtime_error("CreateFiberEx failed");
#else
    impl_->stack.reset(new char[stack_size]); // left untouched so pages stay uncommitted
    if (getcontext(&impl_->ctx) != 0) throw std::runtime_error("getcontext failed");
    impl_->ctx.uc_stack.ss_sp = impl_->stack.get();
    impl_->ctx.uc_stack.ss_size = stack_size;
    impl_->ctx.uc_link = nullptr;
    const auto bits = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(impl_.get()));
    makecontext(&impl_->ctx, reinterpret_cast<void (*)()>(&Impl::entry), 2,
                static_cast<unsigned>(bits >> 32), static_cast<unsigned>(bits & 0xffffffffu));
#endif
}

Fiber::~Fiber() {
#ifdef _WIN32
    if (impl_->adopted) {
        if (impl_->converted) ConvertFiberToThread();
    } else if (impl_->handle) {
        DeleteFiber(impl_->handle);
    }
#endif
}

void Fiber::switch_to(Fiber& from, Fiber& to) {
#ifdef _WIN32
    (void)from;
    SwitchToFiber(to.impl_->handle);
#else
    swapcontext(&from.impl_->ctx, &to.impl_->ctx);
#endif
}

} // namespace anypsp

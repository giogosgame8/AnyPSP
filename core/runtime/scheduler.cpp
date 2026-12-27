#include "runtime/scheduler.hpp"

#ifdef _WIN32
#include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#include <ucontext.h>

#include <vector>
#endif

namespace anypsp {
namespace {

#if !defined(_WIN32) && (defined(__unix__) || defined(__APPLE__))
// POSIX cooperative fibers backed by ucontext (getcontext/makecontext/swapcontext).
struct PosixFiber {
    ucontext_t ctx{};
    std::vector<char> stack;
    int32_t uid = 0;
    Scheduler* owner = nullptr;
    std::function<void()> fn;
    bool finished = false;
};

struct PosixMain {
    ucontext_t ctx{};
};

thread_local PosixFiber* t_posix_current = nullptr;
#endif

} // namespace

Scheduler::~Scheduler() {
    reset_fibers();
}

int32_t Scheduler::create_thread(const std::string& name, uint32_t entry_addr, int32_t priority,
                                 uint32_t stack_size) {
    const int32_t uid = next_uid_++;
    threads_.push_back(ThreadInfo{uid, name, entry_addr, priority, stack_size, false, false, nullptr});
    return uid;
}

const ThreadInfo* Scheduler::find_thread(int32_t uid) const {
    for (const auto& t : threads_) {
        if (t.uid == uid) return &t;
    }
    return nullptr;
}

ThreadInfo* Scheduler::find_thread_mut(int32_t uid) {
    for (auto& t : threads_) {
        if (t.uid == uid) return &t;
    }
    return nullptr;
}

#ifdef _WIN32
void __stdcall Scheduler::fiber_trampoline(void* param) {
    auto* task = static_cast<FiberTask*>(param);
    if (task && task->fn) {
        task->fn();
    }
    if (task) {
        task->finished = true;
        if (task->owner && task->owner->main_fiber_) {
            SwitchToFiber(task->owner->main_fiber_);
        }
    }
}
#elif defined(__unix__) || defined(__APPLE__)
void Scheduler::fiber_trampoline() {
    PosixFiber* fiber = t_posix_current;
    if (fiber == nullptr) return;
    if (fiber->fn) {
        fiber->fn();
    }
    fiber->finished = true;
    t_posix_current = nullptr;
    auto* main = static_cast<PosixMain*>(fiber->owner->main_fiber_);
    if (main != nullptr) {
        swapcontext(&fiber->ctx, &main->ctx);
    }
}
#endif

int32_t Scheduler::spawn_fiber(const std::string& name, std::function<void()> fn) {
    const int32_t uid = create_thread(name, 0, 32, 0x40000u);
    FiberTask task;
    task.uid = uid;
    task.fn = std::move(fn);
    task.owner = this;
    fiber_tasks_.push_back(std::move(task));
    return uid;
}

void Scheduler::yield_current() {
#ifdef _WIN32
    if (main_fiber_) {
        SwitchToFiber(main_fiber_);
    }
#elif defined(__unix__) || defined(__APPLE__)
    PosixFiber* fiber = t_posix_current;
    if (fiber != nullptr && fiber->owner != nullptr && fiber->owner->main_fiber_ != nullptr) {
        auto* main = static_cast<PosixMain*>(fiber->owner->main_fiber_);
        swapcontext(&fiber->ctx, &main->ctx);
    }
#endif
}

void Scheduler::run_all_fibers() {
#ifdef _WIN32
    const bool converted = (GetCurrentFiber() == nullptr || GetCurrentFiber() == reinterpret_cast<void*>(0x1E00));
    if (!main_fiber_) {
        main_fiber_ = ConvertThreadToFiber(nullptr);
        if (!main_fiber_) {
            main_fiber_ = GetCurrentFiber();
        }
    }

    // Create OS fibers lazily so vector reallocation never invalidates pointers.
    for (auto& task : fiber_tasks_) {
        if (!task.handle && !task.finished) {
            task.owner = this;
            task.handle = CreateFiber(0, &Scheduler::fiber_trampoline, &task);
        }
    }

    bool any_active = true;
    while (any_active) {
        any_active = false;
        for (size_t i = 0; i < fiber_tasks_.size(); ++i) {
            auto& task = fiber_tasks_[i];
            if (!task.finished && task.handle) {
                any_active = true;
                current_fiber_index_ = i;
                current_uid_ = task.uid;
                SwitchToFiber(task.handle);
            }
        }
    }
    current_uid_ = 0;
    (void)converted;
#elif defined(__unix__) || defined(__APPLE__)
    if (main_fiber_ == nullptr) {
        main_fiber_ = new PosixMain();
    }
    auto* main = static_cast<PosixMain*>(main_fiber_);

    // Create POSIX fibers lazily; each has its own stack and ucontext.
    for (auto& task : fiber_tasks_) {
        if (!task.handle && !task.finished) {
            auto* fiber = new PosixFiber();
            fiber->uid = task.uid;
            fiber->owner = this;
            fiber->fn = task.fn;
            constexpr size_t kFiberStackSize = 128 * 1024;
            fiber->stack.resize(kFiberStackSize);
            getcontext(&fiber->ctx);
            fiber->ctx.uc_stack.ss_sp = fiber->stack.data();
            fiber->ctx.uc_stack.ss_size = fiber->stack.size();
            fiber->ctx.uc_link = &main->ctx;
            makecontext(&fiber->ctx, &Scheduler::fiber_trampoline, 0);
            task.handle = fiber;
        }
    }

    bool any_active = true;
    while (any_active) {
        any_active = false;
        for (size_t i = 0; i < fiber_tasks_.size(); ++i) {
            if (fiber_tasks_[i].finished || !fiber_tasks_[i].handle) continue;
            any_active = true;
            auto* fiber = static_cast<PosixFiber*>(fiber_tasks_[i].handle);
            current_fiber_index_ = i;
            current_uid_ = fiber_tasks_[i].uid;
            t_posix_current = fiber;
            swapcontext(&main->ctx, &fiber->ctx);
            t_posix_current = nullptr;
            if (i < fiber_tasks_.size()) fiber_tasks_[i].finished = fiber->finished;
        }
    }
    current_uid_ = 0;
#else
    for (auto& task : fiber_tasks_) {
        if (!task.finished && task.fn) {
            current_uid_ = task.uid;
            task.fn();
            task.finished = true;
        }
    }
    current_uid_ = 0;
#endif
}

void Scheduler::reset_fibers() {
#ifdef _WIN32
    for (auto& task : fiber_tasks_) {
        if (task.handle) {
            DeleteFiber(task.handle);
            task.handle = nullptr;
        }
    }
#elif defined(__unix__) || defined(__APPLE__)
    for (auto& task : fiber_tasks_) {
        if (task.handle) {
            delete static_cast<PosixFiber*>(task.handle);
            task.handle = nullptr;
        }
    }
    if (main_fiber_) {
        delete static_cast<PosixMain*>(main_fiber_);
        main_fiber_ = nullptr;
    }
#endif
    fiber_tasks_.clear();
    current_uid_ = 0;
}

} // namespace anypsp

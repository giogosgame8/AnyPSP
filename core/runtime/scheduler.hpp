#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace anypsp {

struct ThreadInfo {
    int32_t uid = 0;
    std::string name;
    uint32_t entry_addr = 0;
    int32_t priority = 32;
    uint32_t stack_size = 0;
    bool running = false;
    bool finished = false;
    void* fiber = nullptr;
};

class Scheduler {
public:
    Scheduler() = default;
    ~Scheduler();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    int32_t create_thread(const std::string& name, uint32_t entry_addr, int32_t priority,
                          uint32_t stack_size);
    const ThreadInfo* find_thread(int32_t uid) const;
    ThreadInfo* find_thread_mut(int32_t uid);
    size_t thread_count() const { return threads_.size(); }

    /// Cooperative fiber execution (uses Win32 CreateFiber/SwitchToFiber on Windows,
    /// direct inline execution fallback on non-Windows platforms).
    int32_t spawn_fiber(const std::string& name, std::function<void()> fn);
    void yield_current();
    void run_all_fibers();
    int32_t current_thread_uid() const { return current_uid_; }
    void reset_fibers();

private:
    struct FiberTask {
        int32_t uid = 0;
        std::function<void()> fn;
        void* handle = nullptr;
        bool finished = false;
        Scheduler* owner = nullptr;
    };

#ifdef _WIN32
    static void __stdcall fiber_trampoline(void* param);
#elif defined(__unix__) || defined(__APPLE__)
    static void fiber_trampoline();
#endif

    int32_t next_uid_ = 1;
    int32_t current_uid_ = 0;
    size_t current_fiber_index_ = 0;
    void* main_fiber_ = nullptr;
    std::vector<ThreadInfo> threads_;
    std::vector<FiberTask> fiber_tasks_;
};

} // namespace anypsp

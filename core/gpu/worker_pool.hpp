#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace anypsp::gpu {

/// Threads that share out short pieces of work. The threads sleep while there is none.
class WorkerPool {
public:
    /// `threads` counts the caller, which works along.
    explicit WorkerPool(uint32_t threads);
    ~WorkerPool();
    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    /// Calls `work` once for every number below `count`, in any order and at the same time.
    /// Returns when all are done. `count` is at most 65535, and `work` must not throw.
    void run(uint32_t count, const std::function<void(uint32_t)>& work);

    uint32_t threads() const { return static_cast<uint32_t>(m_threads.size()) + 1u; }

private:
    void work_loop();
    bool take_one();

    // Number of the job in the upper half, then the next piece and the number of pieces.
    std::atomic<uint64_t> m_state{0};
    std::atomic<uint32_t> m_done{0};
    std::atomic<bool> m_stop{false};
    const std::function<void(uint32_t)>* m_work = nullptr;
    std::vector<std::thread> m_threads;
};

} // namespace anypsp::gpu

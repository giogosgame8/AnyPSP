#pragma once

#include <algorithm>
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

    /// Calls `work` with the first and the end of every part of `count` things. Few things are done by the caller alone, because
    /// waking the others takes longer.
    template <typename Work> void share(size_t count, size_t worth_it, const Work& work) {
        constexpr size_t kMostParts = 64;
        const size_t part = std::max(worth_it / 4u, (count + kMostParts - 1u) / kMostParts);
        if (count < worth_it || m_threads.empty()) return work(size_t{0}, count);
        run(static_cast<uint32_t>((count + part - 1u) / part), [&](uint32_t i) { work(i * part, std::min(count, (i + 1u) * part)); });
    }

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

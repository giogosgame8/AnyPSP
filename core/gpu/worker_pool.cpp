#include "gpu/worker_pool.hpp"

namespace anypsp::gpu {
namespace {

constexpr uint32_t piece_of(uint64_t state) { return static_cast<uint32_t>(state >> 16) & 0xFFFFu; }
constexpr uint32_t count_of(uint64_t state) { return static_cast<uint32_t>(state) & 0xFFFFu; }

} // namespace

WorkerPool::WorkerPool(uint32_t threads) {
    for (uint32_t i = 1; i < threads; ++i) m_threads.emplace_back([this] { work_loop(); });
}

WorkerPool::~WorkerPool() {
    m_stop = true;
    m_state += uint64_t{1} << 32;
    m_state.notify_all();
    for (auto& thread : m_threads) thread.join();
}

bool WorkerPool::take_one() {
    uint64_t state = m_state.load(std::memory_order_acquire);
    for (;;) {
        const uint32_t piece = piece_of(state);
        if (piece >= count_of(state)) return false;
        // Succeeds only while the job is still the same one, so m_work belongs to it.
        if (m_state.compare_exchange_weak(state, state + 0x10000u, std::memory_order_acq_rel)) {
            (*m_work)(piece);
            m_done.fetch_add(1, std::memory_order_release);
            return true;
        }
    }
}

void WorkerPool::work_loop() {
    // Draws follow each other closely, so look out for the next one before going to sleep.
    constexpr uint32_t kLooks = 2000;
    uint32_t idle = 0;
    while (!m_stop.load(std::memory_order_relaxed)) {
        if (take_one()) {
            idle = 0;
            continue;
        }
        if (++idle < kLooks) {
            std::this_thread::yield();
            continue;
        }
        const uint64_t state = m_state.load(std::memory_order_acquire);
        if (piece_of(state) >= count_of(state) && !m_stop) m_state.wait(state, std::memory_order_acquire);
        idle = 0;
    }
}

void WorkerPool::run(uint32_t count, const std::function<void(uint32_t)>& work) {
    if (count == 0) return;
    if (m_threads.empty() || count == 1) {
        for (uint32_t i = 0; i < count; ++i) work(i);
        return;
    }
    m_work = &work;
    m_done.store(0, std::memory_order_relaxed);
    const uint64_t job = (m_state.load(std::memory_order_relaxed) >> 32) + 1u;
    m_state.store((job << 32) | count, std::memory_order_release);
    m_state.notify_all();
    while (take_one()) {}
    while (m_done.load(std::memory_order_acquire) != count) std::this_thread::yield();
}

} // namespace anypsp::gpu

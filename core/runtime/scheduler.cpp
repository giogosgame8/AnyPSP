#include "runtime/scheduler.hpp"

namespace anypsp {

int32_t Scheduler::create_thread(const std::string& name, uint32_t entry_addr, int32_t priority,
                                 uint32_t stack_size) {
    const int32_t uid = next_uid_++;
    threads_.push_back(ThreadInfo{uid, name, entry_addr, priority, stack_size, false});
    return uid;
}

const ThreadInfo* Scheduler::find_thread(int32_t uid) const {
    for (const auto& t : threads_) {
        if (t.uid == uid) return &t;
    }
    return nullptr;
}

} // namespace anypsp

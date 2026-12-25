#pragma once

#include <cstdint>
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
};

class Scheduler {
public:
    int32_t create_thread(const std::string& name, uint32_t entry_addr, int32_t priority,
                          uint32_t stack_size);
    const ThreadInfo* find_thread(int32_t uid) const;
    size_t thread_count() const { return threads_.size(); }

private:
    int32_t next_uid_ = 1;
    std::vector<ThreadInfo> threads_;
};

} // namespace anypsp

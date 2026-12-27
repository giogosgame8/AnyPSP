#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace anypsp {

// Registry data survives handle closure but never crosses guest address spaces.
struct GuestRegistry {
    struct Key {
        uint32_t id;
        uint32_t type;
        std::vector<uint8_t> bytes;
    };
    struct Category {
        uint32_t registry;
        std::string path;
    };
    using Keys = std::map<std::string, Key>;
    using Tree = std::map<std::string, Keys>;
    std::map<std::string, Tree> stores;
    std::map<uint32_t, std::string> handles;
    std::map<uint32_t, Category> categories;
    uint32_t next_registry = 1;
    uint32_t next_category = 100;
    uint32_t next_key = 1;
    std::size_t allocated = 0;
};

} // namespace anypsp

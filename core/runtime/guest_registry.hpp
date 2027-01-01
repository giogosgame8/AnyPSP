#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace anypsp {

/// Registry data survives handle closure but never crosses guest address spaces.
struct GuestRegistry {
    static constexpr uint32_t kFolder = 1, kNumber = 2, kText = 3, kData = 4;
    struct Key {
        uint32_t id = 0;
        uint32_t type = 0;
        std::vector<uint8_t> bytes;
    };
    using Keys = std::vector<std::pair<std::string, Key>>; ///< in the order in which they were made
    using Tree = std::map<std::string, Keys>;              ///< by the whole path of the folder

    static Keys::iterator find(Keys& keys, const std::string& name) {
        return std::find_if(keys.begin(), keys.end(), [&](const auto& entry) { return entry.first == name; });
    }
    static void set(Keys& keys, const std::string& name, Key key) {
        if (const auto it = find(keys, name); it != keys.end()) it->second = std::move(key);
        else keys.emplace_back(name, std::move(key));
    }

    Tree tree; ///< empty until the first use
    uint32_t open_count = 0;
    std::map<uint32_t, std::string> categories; ///< the open ones with their paths
    uint32_t next_category = 100;
    uint32_t next_key = 1;
};

} // namespace anypsp

#pragma once

#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace anypsp::prx {

/// The part of a sound file to play, and the buffer that the program loads it into piece by piece.
struct InputStream {
    GuestMemory* owner = nullptr;
    int64_t start = 0, end = 0; ///< in the file
    // The input buffer is filled in two halves, one after the other. All positions count from
    // `origin`, the place in the stream of the last start or jump.
    uint32_t input = 0, half = 0;
    int64_t origin = 0, written = 0, consumed = 0;

    struct Free {
        uint32_t address = 0, bytes = 0, position = 0; ///< `position` is in the file
    };

    uint32_t capacity() const { return half * 2u; }
    int64_t position() const { return start + origin + written; }
    /// A half can be filled again when all of it was used.
    int64_t room() const { return capacity() + consumed / half * half - written; }
    int64_t available() const { return std::min(written, end - start - origin) - consumed; }
    bool all_loaded() const { return position() >= end; }
    bool needs_data() const { return !all_loaded() && room() >= half; }

    void jump(int64_t offset) {
        origin = offset;
        written = consumed = 0;
    }

    /// Where the next data belongs. All zero when there is no room for it.
    Free free_part() const {
        if (all_loaded() || room() <= 0) return {};
        const int64_t at = ((written % capacity()) + capacity()) % capacity();
        const int64_t bytes = written < 0 ? room() : std::min(room(), capacity() - at);
        return {input + static_cast<uint32_t>(at), static_cast<uint32_t>(bytes), static_cast<uint32_t>(position())};
    }

    /// The next bytes, at most `limit`.
    std::vector<uint8_t> peek(uint32_t limit) const {
        const auto size = static_cast<uint32_t>(std::clamp<int64_t>(available(), 0, limit));
        const auto at = static_cast<uint32_t>(consumed % capacity());
        const uint32_t first = std::min(size, capacity() - at);
        std::vector<uint8_t> data(size);
        try {
            owner->read_block(input + at, data.data(), first);
            owner->read_block(input, data.data() + first, size - first);
        } catch (const MemoryAccessError&) {
            return {};
        }
        return data;
    }
};

} // namespace anypsp::prx

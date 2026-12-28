#pragma once

#include "audio/music_alarm.hpp"
#include "runtime/guest_registry.hpp"

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace anypsp {

constexpr uint32_t SCRATCHPAD_BASE = 0x00010000u;
constexpr uint32_t SCRATCHPAD_SIZE = 0x00004000u; // 16 KiB

constexpr uint32_t VRAM_BASE = 0x04000000u;
constexpr uint32_t VRAM_SIZE = 0x00200000u; // 2 MiB

constexpr uint32_t USER_RAM_BASE = 0x08000000u;
constexpr uint32_t USER_RAM_SIZE = 0x02000000u; // 32 MiB

class MemoryAccessError : public std::runtime_error {
public:
    explicit MemoryAccessError(uint32_t addr, const std::string& msg)
        : std::runtime_error(msg), addr_(addr) {}
    uint32_t address() const { return addr_; }

private:
    uint32_t addr_;
};

class GuestMemory {
public:
    GuestMemory();

    static constexpr uint32_t mask_addr(uint32_t addr) { return addr & 0x1FFFFFFFu; }

    uint8_t* host_ptr(uint32_t addr, size_t size = 1);
    const uint8_t* host_ptr(uint32_t addr, size_t size = 1) const;

    uint8_t read_u8(uint32_t addr) const;
    uint16_t read_u16(uint32_t addr) const;
    uint32_t read_u32(uint32_t addr) const;

    void write_u8(uint32_t addr, uint8_t v);
    void write_u16(uint32_t addr, uint16_t v);
    void write_u32(uint32_t addr, uint32_t v);

    void write_block(uint32_t addr, const void* src, size_t len);
    void read_block(uint32_t addr, void* dst, size_t len) const;

    /// Width in bytes of the lines that the VRAM mirrors are arranged for (0, or 0x200 to 0x1000).
    /// Returns the previous one.
    uint32_t set_vram_translation(uint32_t width);

    std::string read_cstr(uint32_t addr, size_t max_len = 256) const;

    // HLE object state belongs to this guest address space, not a host thread.
    GuestRegistry& registry() { return registry_; }
    std::map<uint32_t, uint32_t>& paf_allocations() { return paf_allocations_; }
    audio::MusicAlarmTimeStates& music_alarm_times() { return music_alarm_times_; }

private:
    uint8_t* translate(uint32_t addr, size_t size) const;
    uint32_t vram_mirror_offset(uint32_t offset) const;

    mutable std::vector<uint8_t> scratchpad_;
    mutable std::vector<uint8_t> vram_;
    mutable std::vector<uint8_t> ram_;
    uint32_t vram_translation_ = 0x400u;
    GuestRegistry registry_;
    std::map<uint32_t, uint32_t> paf_allocations_;
    audio::MusicAlarmTimeStates music_alarm_times_;
};

} // namespace anypsp

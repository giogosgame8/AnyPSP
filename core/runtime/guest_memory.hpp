#pragma once

#include "audio/music_alarm.hpp"
#include "runtime/guest_registry.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Compilers would rather call these small functions from the large ones of a recompiled program.
#ifdef _MSC_VER
#define ANYPSP_INLINE __forceinline
#else
#define ANYPSP_INLINE inline __attribute__((always_inline))
#endif

namespace anypsp {

static_assert(std::endian::native == std::endian::little);

constexpr uint32_t SCRATCHPAD_BASE = 0x00010000u;
constexpr uint32_t SCRATCHPAD_SIZE = 0x00004000u; // 16 KiB

constexpr uint32_t VRAM_BASE = 0x04000000u;
constexpr uint32_t VRAM_SIZE = 0x00200000u; // 2 MiB

constexpr uint32_t USER_RAM_BASE = 0x08000000u;
constexpr uint32_t USER_RAM_SIZE = 0x02000000u; // 32 MiB
constexpr uint32_t LARGE_RAM_SIZE = 0x04000000u; // 64 MiB, of a PSP-2000 and later ones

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
    ~GuestMemory() { finish_video_memory(); }
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    /// Main memory of a PSP-2000. Only before the program and its data are in memory.
    void use_large_memory();
    uint32_t main_memory_size() const { return ram_size_; }

    static constexpr uint32_t mask_addr(uint32_t addr) { return addr & 0x1FFFFFFFu; }

    /// For whoever may write to the memory.
    uint8_t* host_ptr(uint32_t addr, size_t size = 1);
    const uint8_t* host_ptr(uint32_t addr, size_t size = 1) const;

    /// For the graphics processor itself: does not finish what it still has to draw.
    uint8_t* device_ptr(uint32_t addr, size_t size) const { return find(addr, size); }
    /// The same, or null when not all of it is there.
    uint8_t* device_ptr_if_there(uint32_t addr, size_t size) const { return locate(addr, size); }
    /// Called with a start and a size in video memory before anything else looks there or writes to it, once for each of its blocks
    /// of 4096 bytes. True when nobody needs to be asked for the other blocks either.
    using VideoMemoryWatch = std::function<bool(uint32_t start, uint32_t size)>;
    /// From now on the whole of video memory is watched again.
    void watch_video_memory(VideoMemoryWatch watch) {
        video_watch_ = std::move(watch);
        video_asked_.fill(false);
    }

    /// Changes when the system has written to memory or the program made its writes visible to other
    /// processors. Until then those need not look at the same data again.
    uint32_t data_version() const { return data_version_; }
    void data_changed() { ++data_version_; }

    /// Main memory in one piece, which nearly all accesses go to, or nullptr for everything else.
    ANYPSP_INLINE uint8_t* main_memory(uint32_t addr, uint32_t size) const {
        const uint32_t at = mask_addr(addr) - USER_RAM_BASE;
        return at <= ram_size_ - size ? ram_.data() + at : nullptr;
    }

    ANYPSP_INLINE uint8_t read_u8(uint32_t addr) const { return read<uint8_t>(addr); }
    ANYPSP_INLINE uint16_t read_u16(uint32_t addr) const { return read<uint16_t>(addr); }
    ANYPSP_INLINE uint32_t read_u32(uint32_t addr) const { return read<uint32_t>(addr); }

    ANYPSP_INLINE void write_u8(uint32_t addr, uint8_t v) { write(addr, v); }
    ANYPSP_INLINE void write_u16(uint32_t addr, uint16_t v) { write(addr, v); }
    ANYPSP_INLINE void write_u32(uint32_t addr, uint32_t v) { write(addr, v); }

    void write_block(uint32_t addr, const void* src, size_t len);
    void read_block(uint32_t addr, void* dst, size_t len) const;

    /// Width in bytes of the lines that the VRAM mirrors are arranged for (0, or 0x200 to 0x1000).
    /// Returns the previous one.
    uint32_t set_vram_translation(uint32_t width);
    uint32_t vram_translation() const { return vram_translation_; }
    /// The mirrors change the order of memory only inside aligned blocks of this many bytes.
    uint32_t vram_mirror_block() const { return vram_translation_ ? std::bit_ceil(vram_translation_ * 16u) : 0x800u; }

    std::string read_cstr(uint32_t addr, size_t max_len = 256) const;

    // HLE object state belongs to this guest address space, not a host thread.
    GuestRegistry& registry() { return registry_; }
    std::map<uint32_t, uint32_t>& paf_allocations() { return paf_allocations_; }
    audio::MusicAlarmTimeStates& music_alarm_times() { return music_alarm_times_; }

private:
    template <typename T> ANYPSP_INLINE T read(uint32_t addr) const {
        const uint8_t* from = main_memory(addr, sizeof(T));
        if (!from) [[unlikely]] from = translate(addr, sizeof(T));
        T v;
        std::memcpy(&v, from, sizeof(T)); // the PSP and all computers this runs on store the low byte first
        return v;
    }
    template <typename T> ANYPSP_INLINE void write(uint32_t addr, T v) {
        uint8_t* to = main_memory(addr, sizeof(T));
        if (!to) [[unlikely]] to = translate(addr, sizeof(T));
        std::memcpy(to, &v, sizeof(T));
    }
    uint8_t* translate(uint32_t addr, size_t size) const;
    uint8_t* locate(uint32_t addr, size_t size) const; // null when it is not there
    uint8_t* find(uint32_t addr, size_t size) const;   // throws then
    void finish_video_memory() const {
        if (video_watch_) std::exchange(video_watch_, nullptr)(0, VRAM_SIZE);
    }
    void ask_video_watch(uint32_t offset, size_t size) const;
    uint32_t vram_mirror_offset(uint32_t offset) const;

    mutable std::vector<uint8_t> scratchpad_;
    mutable std::vector<uint8_t> vram_;
    mutable std::vector<uint8_t> ram_;
    uint32_t ram_size_ = USER_RAM_SIZE;
    uint32_t vram_translation_ = 0x400u;
    static constexpr uint32_t kVideoBlock = 4096;
    mutable VideoMemoryWatch video_watch_;
    mutable std::array<bool, VRAM_SIZE / kVideoBlock> video_asked_{};
    uint32_t data_version_ = 0;
    GuestRegistry registry_;
    std::map<uint32_t, uint32_t> paf_allocations_;
    audio::MusicAlarmTimeStates music_alarm_times_;
};

} // namespace anypsp

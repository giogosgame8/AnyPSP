#include "runtime/guest_memory.hpp"

#include <cstring>
#include <iomanip>
#include <sstream>

namespace anypsp {

GuestMemory::GuestMemory()
    : scratchpad_(SCRATCHPAD_SIZE, 0), vram_(VRAM_SIZE, 0), ram_(USER_RAM_SIZE, 0) {}

uint8_t* GuestMemory::translate(uint32_t addr, size_t size) const {
    const uint64_t m = mask_addr(addr);
    if (m >= USER_RAM_BASE && m + size <= static_cast<uint64_t>(USER_RAM_BASE) + USER_RAM_SIZE) {
        return ram_.data() + static_cast<size_t>(m - USER_RAM_BASE);
    }
    if (m >= VRAM_BASE && m + size <= static_cast<uint64_t>(VRAM_BASE) + VRAM_SIZE) {
        return vram_.data() + static_cast<size_t>(m - VRAM_BASE);
    }
    if (m >= SCRATCHPAD_BASE && m + size <= static_cast<uint64_t>(SCRATCHPAD_BASE) + SCRATCHPAD_SIZE) {
        return scratchpad_.data() + static_cast<size_t>(m - SCRATCHPAD_BASE);
    }
    std::ostringstream oss;
    oss << "Bad guest memory access at 0x" << std::hex << std::uppercase << std::setw(8)
        << std::setfill('0') << addr << " (size=" << std::dec << size << ")";
    throw MemoryAccessError(addr, oss.str());
}

uint8_t* GuestMemory::host_ptr(uint32_t addr, size_t size) { return translate(addr, size); }
const uint8_t* GuestMemory::host_ptr(uint32_t addr, size_t size) const {
    return translate(addr, size);
}

uint8_t GuestMemory::read_u8(uint32_t addr) const { return *translate(addr, 1); }

uint16_t GuestMemory::read_u16(uint32_t addr) const {
    const uint8_t* p = translate(addr, 2);
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t GuestMemory::read_u32(uint32_t addr) const {
    const uint8_t* p = translate(addr, 4);
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void GuestMemory::write_u8(uint32_t addr, uint8_t v) { *translate(addr, 1) = v; }

void GuestMemory::write_u16(uint32_t addr, uint16_t v) {
    uint8_t* p = translate(addr, 2);
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

void GuestMemory::write_u32(uint32_t addr, uint32_t v) {
    uint8_t* p = translate(addr, 4);
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void GuestMemory::write_block(uint32_t addr, const void* src, size_t len) {
    if (len == 0) return;
    std::memcpy(translate(addr, len), src, len);
}

void GuestMemory::read_block(uint32_t addr, void* dst, size_t len) const {
    if (len == 0) return;
    std::memcpy(dst, translate(addr, len), len);
}

std::string GuestMemory::read_cstr(uint32_t addr, size_t max_len) const {
    std::string out;
    out.reserve(64);
    for (size_t i = 0; i < max_len; ++i) {
        const uint8_t c = read_u8(addr + static_cast<uint32_t>(i));
        if (c == '\0') break;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

} // namespace anypsp

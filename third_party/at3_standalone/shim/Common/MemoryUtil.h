// Stand-in for PPSSPP's header of this name.
#pragma once

#include <cstddef>
#include <new>

inline void* AllocateAlignedMemory(size_t size, size_t) {
    return ::operator new(size, std::align_val_t{32}, std::nothrow);
}
inline void FreeAlignedMemory(void* ptr) { ::operator delete(ptr, std::align_val_t{32}); }

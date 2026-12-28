#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>

namespace anypsp::vfpu {

/// Index in CpuContext::vf of a matrix element. Columns are stored contiguously, so
/// `lv.q C000` fills vf[0..3].
constexpr uint32_t element_index(uint32_t matrix, uint32_t column, uint32_t row) {
    return matrix * 16u + column * 4u + row;
}

/// Index of a single register (S000..S733) given its 7-bit encoding.
constexpr uint32_t single_index(uint32_t reg) {
    return element_index((reg >> 2) & 7u, reg & 3u, (reg >> 5) & 3u);
}

/// Index of element `i` of the `n`-element vector register `reg` (n = 1..4).
constexpr uint32_t vector_index(uint32_t reg, uint32_t n, uint32_t i) {
    if (n == 1u) return single_index(reg);
    const uint32_t matrix = (reg >> 2) & 7u;
    const uint32_t line = reg & 3u;
    const uint32_t offset = (n == 3u) ? ((reg >> 6) & 1u) : ((reg >> 5) & 2u);
    const uint32_t pos = (offset + i) & 3u;
    return (reg & 0x20u) ? element_index(matrix, pos, line) : element_index(matrix, line, pos);
}

/// Index of element (vector `v`, position `i`) of the `n` by `n` matrix register `reg`.
constexpr uint32_t matrix_index(uint32_t reg, uint32_t n, uint32_t v, uint32_t i) {
    return vector_index((reg & ~3u) | ((reg + v) & 3u), n == 1u ? 4u : n, i);
}

/// Executes one non-branch VFPU instruction, including the coprocessor moves and
/// the vector loads and stores. Throws std::runtime_error for unknown encodings.
void execute(CpuContext* ctx, uint32_t raw);

/// Condition tested by bvt/bvf and their "likely" forms: CC bits 0-5, false otherwise.
inline bool condition(const CpuContext* ctx, uint32_t cc) {
    return cc < 6u && ((ctx->vfpu.cc >> cc) & 1u) != 0u;
}

/// Control registers 128-255 as seen by mfvc/vmfvc and mtvc/vmtvc.
uint32_t read_control(const CpuContext* ctx, uint32_t reg);
void write_control(CpuContext* ctx, uint32_t reg, uint32_t value);

} // namespace anypsp::vfpu

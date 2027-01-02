#pragma once

#include <cstdint>

namespace anypsp::nid {
class NidRegistry;
}
namespace anypsp {
struct CpuContext;
class GuestMemory;
}

namespace anypsp::prx {

/// Memory partitions of the kernel, shared by every handler that gives memory to the
/// guest. Sizes are rounded to 0x100 bytes, as on the PSP.
namespace sysmem {

constexpr uint32_t kUserPartition = 2;
constexpr uint32_t kUserStart = 0x08800000u;
constexpr uint32_t kVolatileStart = 0x08400000u;

enum class Placement : uint32_t { Low = 0, High = 1, Address = 2, LowAligned = 3, HighAligned = 4 };

constexpr uint32_t kErrIllegalPermission = 0x800200D1u;
constexpr uint32_t kErrIllegalPartition = 0x800200D2u;
constexpr uint32_t kErrPartitionInUse = 0x800200D6u; // kernel partition requested by a user program
constexpr uint32_t kErrIllegalType = 0x800200D8u;
constexpr uint32_t kErrAllocFailed = 0x800200D9u;
constexpr uint32_t kErrIllegalAlignment = 0x800200E4u;
constexpr uint32_t kErrUnknownUid = 0x800200CBu;

/// End of the partition for programs: 24 MB, or 52 MB for homebrew that asks for the large
/// memory of a PSP-2000. The kernel keeps the last 12 MB of that.
uint32_t user_end(const GuestMemory* memory);
uint32_t user_end(); // of the running program

/// Whether the running program is a kernel module, which may use every partition.
void set_kernel_program(bool kernel);

bool partition_exists(uint32_t partition);

/// Result of a program naming a partition: 0 when it may use it, otherwise
/// kErrIllegalPartition or `kernel_error`.
uint32_t check_user_partition(uint32_t partition, uint32_t kernel_error);
/// Whether the call comes from a module in the kernel's memory or a program that is a kernel module.
/// Those may use every partition.
bool called_from_kernel(const CpuContext* ctx);

/// Frees everything and marks [kUserStart, image_end) as taken by the program.
void reset(uint32_t image_end, const GuestMemory* memory = nullptr);

/// Returns the address of the new block, or 0. `argument` is the address for
/// Placement::Address and the alignment for the aligned placements.
uint32_t allocate(uint32_t partition, Placement placement, uint32_t size, uint32_t argument = 0);

/// The id of the block that holds an address, or 0.
uint32_t block_at(uint32_t partition, uint32_t address);

/// Frees the block that starts at `address`. Returns false when there is none.
bool release(uint32_t address);

/// Memory for a structure of the kernel that programs get to see. It is taken, and cleared, on the first `get` of a
/// running program.
class KernelBlock {
public:
    uint32_t get(GuestMemory& mem, uint32_t size);
    uint32_t address() const; // 0 before the first `get`

private:
    uint32_t m_address = 0, m_program = 0;
};

uint32_t largest_free(uint32_t partition);
uint32_t total_free(uint32_t partition);

} // namespace sysmem

void register_sysmem(nid::NidRegistry& reg);

} // namespace anypsp::prx

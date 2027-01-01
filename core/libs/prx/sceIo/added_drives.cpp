#include "libs/prx/sceIo/added_drives.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <vector>

namespace anypsp::prx::added_drives {
namespace {

constexpr uint32_t kUnsupported = 0x80020325u;
constexpr uint32_t kNoSuchDevice = 0x80020321u;
constexpr uint32_t kDeviceExists = 0x8002032Bu;
constexpr uint32_t kDriveDeleted = 0x80020328u;
constexpr uint32_t kNoMemory = 0x80020190u;

constexpr uint32_t kKernelPartition = 1;
constexpr uint32_t kBlockSize = 0x100; // more than the kernel's own block, whose end drives do not use

std::vector<std::shared_ptr<Drive>> g_drives;

int64_t as_result(uint32_t code) { return static_cast<int32_t>(code); }

uint32_t cleared_block(CpuContext* ctx, uint32_t size) {
    const uint32_t address = sysmem::allocate(kKernelPartition, sysmem::Placement::Low, size);
    if (address != 0) std::fill_n(ctx->mem->host_ptr(address, size), size, uint8_t{0});
    return address;
}

uint32_t function_address(CpuContext* ctx, const Drive& drive, Function function) {
    return ctx->mem->read_u32(ctx->mem->read_u32(drive.table + 16u) + static_cast<uint32_t>(function) * 4u);
}

std::string without_number(const std::string& name) { return name.substr(0, name.find_last_not_of("0123456789") + 1); }

} // namespace

Drive::~Drive() {
    if (entry != 0) sysmem::release(entry);
}

Handle::Handle(CpuContext* ctx, std::shared_ptr<Drive> drive, uint32_t number, uint32_t flags)
    : drive_(std::move(drive)), block_(cleared_block(ctx, kBlockSize)) {
    if (block_ == 0) return;
    ctx->mem->write_u32(block_, flags);
    ctx->mem->write_u32(block_ + 4u, number);
    ctx->mem->write_u32(block_ + 8u, drive_->entry);
    ctx->mem->write_u32(block_ + 12u, ctx->mem->read_u32(drive_->table + 4u));
    ctx->mem->write_u32(block_ + kUserLevel, 4u); // opened by a program, not by the kernel
}

Handle::~Handle() {
    if (block_ != 0) sysmem::release(block_);
}

int64_t Handle::call(CpuContext* ctx, Function function, std::initializer_list<uint32_t> arguments) const {
    if (block_ == 0) return as_result(kNoMemory);
    // Files outlive a drive that is taken away. All that still works is closing them.
    if (drive_->deleted) {
        return function == Function::Close || function == Function::CloseFolder ? 0 : as_result(kDriveDeleted);
    }
    const uint32_t address = function_address(ctx, *drive_, function);
    if (address == 0) return as_result(kUnsupported);
    std::array<uint32_t, 12> registers{block_};
    // The 64-bit offset begins in an even register.
    std::copy(arguments.begin(), arguments.end(), registers.begin() + (function == Function::Seek ? 2 : 1));
    const auto [low, high] = call_guest_function(ctx, address, registers);
    if (function != Function::Seek) return as_result(low);
    return static_cast<int64_t>(static_cast<uint64_t>(low) | static_cast<uint64_t>(high) << 32);
}

int64_t Handle::call_with_path(CpuContext* ctx, Function function, const std::string& path,
                               std::initializer_list<uint32_t> arguments) const {
    const auto size = static_cast<uint32_t>(path.size()) + 1u;
    const uint32_t text = cleared_block(ctx, size);
    if (text == 0) return as_result(kNoMemory);
    struct Release {
        uint32_t address;
        ~Release() { sysmem::release(address); }
    } const release{text};
    ctx->mem->write_block(text, path.c_str(), size);
    std::array<uint32_t, 6> rest{};
    std::copy(arguments.begin(), arguments.end(), rest.begin());
    return call(ctx, function, {text, rest[0], rest[1], rest[2], rest[3], rest[4], rest[5]});
}

std::shared_ptr<Drive> find(const std::string& plain_name) {
    const auto it = std::find_if(g_drives.begin(), g_drives.end(),
                                 [name = without_number(plain_name)](const auto& drive) { return drive->name == name; });
    return it == g_drives.end() ? nullptr : *it;
}

uint32_t number_of(const std::string& plain_name) {
    return static_cast<uint32_t>(std::strtoul(plain_name.c_str() + without_number(plain_name).size(), nullptr, 10));
}

uint32_t add(CpuContext* ctx, uint32_t table, const std::string& name, bool known) {
    if (known || find(name)) return kDeviceExists;
    const auto drive = std::make_shared<Drive>();
    drive->name = name;
    drive->table = table;
    const uint32_t start = function_address(ctx, *drive, Function::Start);
    if (start == 0) return kUnsupported;
    drive->entry = cleared_block(ctx, 16u);
    if (drive->entry == 0) return kNoMemory;
    ctx->mem->write_u32(drive->entry, table);
    // A drive that does not start is not there.
    const uint32_t result = call_guest_function(ctx, start, {drive->entry}).first;
    if ((result & 0x80000000u) != 0u) return result;
    g_drives.push_back(drive);
    return 0;
}

uint32_t remove(CpuContext* ctx, const std::string& name) {
    const auto drive = find(name);
    if (!drive) return kNoSuchDevice;
    const uint32_t stop = function_address(ctx, *drive, Function::Stop);
    if (stop == 0) return kUnsupported;
    std::erase(g_drives, drive);
    const uint32_t result = call_guest_function(ctx, stop, {drive->entry}).first;
    if ((result & 0x80000000u) != 0u) { // it stays
        g_drives.push_back(drive);
        return result;
    }
    drive->deleted = true;
    return 0;
}

void reset() { g_drives.clear(); }

} // namespace anypsp::prx::added_drives

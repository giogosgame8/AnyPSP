#pragma once

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>

namespace anypsp {
struct CpuContext;
}

/// Drives that programs add with sceIoAddDrv: a table of their own functions, which the kernel calls for
/// files on that drive. Structures as in PSPSDK's pspiofilemgr_kernel.h, behaviour as documented by uOFW
/// (kd/iofilemgr).
namespace anypsp::prx::added_drives {

/// Where a drive's block for an open file says how much its owner may do.
inline constexpr uint32_t kUserLevel = 0x74u;

enum class Function : uint32_t {
    Start, Stop, Open, Close, Read, Write, Seek, Control, Remove, MakeFolder, RemoveFolder, OpenFolder, CloseFolder,
    ReadFolder, GetStat, ChangeStat, Rename, ChangeFolder, Mount, Unmount, DeviceControl
};

struct Drive {
    std::string name;   // in small letters and without a number
    uint32_t table = 0; // the program's SceIoDeviceTable
    uint32_t entry = 0; // what its functions get to know the drive by, in the kernel's memory
    bool deleted = false;
    ~Drive();
};

/// A file, a folder or a single call on such a drive, with the block that the drive's functions get.
class Handle {
public:
    Handle(CpuContext* ctx, std::shared_ptr<Drive> drive, uint32_t number, uint32_t flags);
    ~Handle();
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;

    /// Calls a function of the drive with this block and up to seven more arguments. It may block. The result
    /// has 64 bits only for Seek.
    int64_t call(CpuContext* ctx, Function function, std::initializer_list<uint32_t> arguments = {}) const;
    /// The same with a path as the first argument after the block.
    int64_t call_with_path(CpuContext* ctx, Function function, const std::string& path,
                           std::initializer_list<uint32_t> arguments = {}) const;

private:
    std::shared_ptr<Drive> drive_;
    uint32_t block_ = 0;
};

/// The drive with this name, which may end with a number, or nothing.
std::shared_ptr<Drive> find(const std::string& plain_name);
/// That number.
uint32_t number_of(const std::string& plain_name);

/// Returns 0 or an error. `known` tells that the system has a drive of that name.
uint32_t add(CpuContext* ctx, uint32_t table, const std::string& name, bool known);
uint32_t remove(CpuContext* ctx, const std::string& name);

void reset();

} // namespace anypsp::prx::added_drives

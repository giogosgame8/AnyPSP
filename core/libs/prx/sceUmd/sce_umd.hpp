#pragma once

#include <cstdint>
#include <string>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

/// Says whether there is a disc in the drive. There is one until this is called: games always have theirs.
void set_disc_in_drive(bool present);

/// Whether the running program lets its user change discs now, as games on several discs do. From any thread.
bool disc_change_permitted();
/// Puts another disc image into the drive while the program runs. The program sees it at the next vblank. Returns false
/// with the reason when the program does not permit it or the image cannot be read. From any thread.
bool change_disc(const std::string& image, std::string& error);
/// Carries out such a change on the program's side. Called at every vblank.
void service_disc_change(CpuContext* ctx, uint64_t now_us);

/// The kernel's side of the drive, which shares its state with the functions for programs.
namespace umd {
void set_drive_status(CpuContext* ctx);
void clear_drive_status(CpuContext* ctx);
void get_drive_status(CpuContext* ctx);
void set_error_status(CpuContext* ctx);
void get_error_status(CpuContext* ctx);
void convert_error(CpuContext* ctx);
void set_callback_id(CpuContext* ctx);
void get_callback_id(CpuContext* ctx);
void get_event_flag_id(CpuContext* ctx);
void get_disc_info(CpuContext* ctx);
void register_replace_callback(CpuContext* ctx);
void unregister_replace_callback(CpuContext* ctx);
void replace_permit(CpuContext* ctx);
void replace_prohibit(CpuContext* ctx);
} // namespace umd

/// Keeps the kernel's own note of the same permission (sceKernelGetAllowReplaceUmd).
void set_allow_replace_umd(CpuContext* ctx, bool allow);

} // namespace anypsp::prx

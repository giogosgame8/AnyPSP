#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace anypsp::prx {

/// Sets the host directory that holds a folder for each device (`ms0`, `disc0`, ...). An image
/// `disc0.iso` or `disc0.cso` in it takes the place of the `disc0` folder.
void set_vfs_root(const std::string& host_dir);

/// Takes the memory stick and the PSP's own files (`ms0`, `flash0` and `flash1`) from another folder, which all programs
/// share as on a PSP. Only a program's own folder on the memory stick stays in the root. Call before set_vfs_root(). An
/// empty text takes everything from the root.
void set_system_folder(const std::string& host_dir);
/// Where `ms0`, `flash0` and `flash1` are. Empty without a root.
std::filesystem::path vfs_system_folder();

/// Returns the current sandboxed host root directory.
std::string get_vfs_root();

/// Uses an ISO or CSO image as the disc. Throws std::runtime_error when it cannot be read.
void set_disc_image(const std::string& image);
/// The image in use, or an empty text.
std::string vfs_disc_image();

/// Takes away the folder for a program on the memory stick when it is empty: the PSP's menu lists it as a damaged one.
void vfs_drop_empty_program_folder();
/// True when there is a disc image or a disc's files in the `disc0` folder.
bool vfs_has_disc();

/// What is on the disc, as bits: 0x10 a game, 0x20 a video, 0x40 music.
uint32_t vfs_disc_type();

/// The program comes from the disc, so relative paths start in the disc's folder for data.
void start_on_disc();

/// The path with its device, also when it is relative.
std::string vfs_full_path(const std::string& guest_path);

/// Relative paths start in the folder of this file.
void start_in_folder_of(const std::string& guest_path);

/// Resets open VFS file handles (useful in unit tests).
void reset_vfs_handles();

/// True when `fd` refers to an open VFS handle or one of the stdio descriptors.
bool vfs_is_valid_fd(int32_t fd);

/// Closes an open VFS handle. Returns false when `fd` is not open.
bool vfs_close_fd(int32_t fd);

/// Fills a SceIoStat for a host file as if it were on the memory stick. Returns false when it
/// does not exist.
bool vfs_memory_stick_stat(const std::filesystem::path& path, std::array<uint8_t, 88>& stat);

/// Reads a whole file named by a guest path. Returns 0 or an error code.
uint32_t vfs_read_file(const std::string& guest_path, std::vector<uint8_t>& data);

/// Reads an open file from its current position to the end. Returns 0 or an error code.
uint32_t vfs_read_rest(int32_t fd, std::vector<uint8_t>& data);

} // namespace anypsp::prx

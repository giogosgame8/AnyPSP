#pragma once

#include <cstdint>
#include <string>

namespace anypsp::prx {

/// Sets the sandboxed host directory backing `ms0:/` and `disc0:/` paths.
void set_vfs_root(const std::string& host_dir);

/// Returns the current sandboxed host root directory.
std::string get_vfs_root();

/// Resets open VFS file handles (useful in unit tests).
void reset_vfs_handles();

/// True when `fd` refers to an open VFS handle or one of the stdio descriptors.
bool vfs_is_valid_fd(int32_t fd);

/// Closes an open VFS handle. Returns false when `fd` is not open.
bool vfs_close_fd(int32_t fd);

} // namespace anypsp::prx

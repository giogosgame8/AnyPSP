#pragma once

#include <string>

namespace anypsp::prx {

/// Sets the sandboxed host directory backing `ms0:/` and `disc0:/` paths.
void set_vfs_root(const std::string& host_dir);

/// Returns the current sandboxed host root directory.
std::string get_vfs_root();

/// Resets open VFS file handles (useful in unit tests).
void reset_vfs_handles();

} // namespace anypsp::prx

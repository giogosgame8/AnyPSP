#pragma once

#include "libs/prx/sceKernel/kernel_threadman.hpp"

#include <cstdint>
#include <string>

namespace anypsp {
class DispatchTable;
}

namespace anypsp::nid {
class NidRegistry;
}

namespace anypsp::prx {

/// Forgets all loaded modules and registers the running program as the first one.
void reset_modules(CpuContext* ctx, uint32_t entry, const ProgramInfo& program);

/// For loading functions with unknown arguments: gives an id that can be started and stopped.
void load_module_stand_in(CpuContext* ctx);

/// Native code for a module of the program, made from the file with this code_checksum() for this
/// address. It is used when the module is loaded there; anywhere else the interpreter runs it.
void add_recompiled_module(uint64_t checksum, uint32_t address, void (*register_functions)(DispatchTable& table));

/// Saves every module that the program loads as `<address>_<checksum>.prx` in this folder, from which
/// `anypsp-recomp --modules` makes native code.
void keep_modules(const std::string& folder);

void register_module_manager(nid::NidRegistry& reg);

} // namespace anypsp::prx

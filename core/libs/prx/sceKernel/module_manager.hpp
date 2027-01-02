#pragma once

#include "libs/prx/sceKernel/kernel_threadman.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace anypsp {
class DispatchTable;
}

namespace anypsp::nid {
class NidRegistry;
}

namespace anypsp::prx {

/// Forgets all loaded modules and registers the running program as the first one.
void reset_modules(CpuContext* ctx, uint32_t entry, const ProgramInfo& program);

/// The PSP's own menu, which its users bring themselves, needs other modules before it starts. The start list of
/// the firmware names them. Does nothing for other programs; throws std::runtime_error when files are missing.
void start_menu_modules(CpuContext* ctx, const ProgramInfo& program);

/// For loading functions with unknown arguments: gives an id that can be started and stopped.
void load_module_stand_in(CpuContext* ctx);

/// Lists started modules under these names, or takes them off the list again. AnyPSP provides what they hold.
void list_provided_modules(std::span<const std::string_view> names);
void unlist_provided_modules(CpuContext* ctx, std::span<const std::string_view> names);

void sceKernelLoadModuleDNAS(CpuContext* ctx);

/// The kernel's ways to find and load modules. Registered late, where placeholders cannot take their place again.
void register_kernel_modules(nid::NidRegistry& reg);

/// A number that is new for every program that starts.
uint32_t program_number();

/// Whether the program has loaded a module whose name starts like this, also one that AnyPSP stands in for.
bool module_loaded(std::string_view name);
/// The version of the library that such a module holds, 0x0105 for 1.5, when the program brought it along.
std::optional<uint16_t> loaded_module_version(std::string_view name);

/// Native code for a module of the program, made from the file with this code_checksum() for this
/// address. It is used when the module is loaded there; anywhere else the interpreter runs it.
void add_recompiled_module(uint64_t checksum, uint32_t address, void (*register_functions)(DispatchTable& table));

/// Saves every module that the program loads as `<address>_<checksum>.prx` in this folder, from which
/// `anypsp-recomp --modules` makes native code.
void keep_modules(const std::string& folder);

/// kuKernelFindModuleByName(name, out) of custom firmware: copies the kernel's description of a module, the
/// SceModule of the PSPSDK. Returns -1 for bad arguments and -2 when no such module is loaded.
void kuKernelFindModuleByName(CpuContext* ctx);

/// The rights of the program: 1 from the memory stick, 2 over USB or WLAN, 3 an application, 4 the menu.
void sceKernelGetUserLevel(CpuContext* ctx);

void register_module_manager(nid::NidRegistry& reg);

} // namespace anypsp::prx

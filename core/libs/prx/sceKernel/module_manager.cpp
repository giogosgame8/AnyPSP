#include "libs/prx/sceKernel/module_manager.hpp"

#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceUmd/sce_umd.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "loader/elf_loader.hpp"
#include "loader/start_list.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/code_recorder.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

// ModuleMgrForUser: loads decrypted PRX files while the program runs. A module is relocated to
// the memory it gets, its imports are linked to AnyPSP's libraries or to the exports of other
// modules, and its code runs in the interpreter. Results follow pspautotests `modules`; error
// names are those of PSPSDK's pspkerror.h.

namespace anypsp::prx {
namespace {

constexpr uint32_t kErrError = 0x80020001u;
constexpr uint32_t kErrIllegalAddress = 0x800200D3u;
constexpr uint32_t kErrAllocFailed = 0x800200D9u;
constexpr uint32_t kErrUnknownModule = 0x8002012Eu;
constexpr uint32_t kErrIllegalPartition = 0x80020132u;
constexpr uint32_t kErrNotStarted = 0x80020134u;
constexpr uint32_t kErrAlreadyStopped = 0x80020135u;
constexpr uint32_t kErrCannotStop = 0x80020136u;
constexpr uint32_t kErrNotRemovable = 0x80020138u;
constexpr uint32_t kErrUnsupportedType = 0x80020148u;
constexpr uint32_t kErrIllegalSize = 0x800201BCu;

constexpr uint16_t kKernelModule = 0x1000u;
constexpr uint32_t kBreakInstruction = 0x0000004Du;

enum class State { Loaded, Started, Stopped };

struct Import {
    std::string library;
    uint32_t nid = 0;
    const nid::NidEntry* provided = nullptr; // by AnyPSP
};

struct Export {
    std::string library;
    uint32_t nid = 0;
    uint32_t address = 0;
};

struct Module {
    ProgramInfo info;
    State state = State::Loaded;
    uint32_t entry = loader::kNoEntryPoint;
    uint32_t block = 0; // its memory, 0 for the program and for stand-ins
    std::optional<uint32_t> start, stop;
    std::optional<std::array<uint32_t, 4>> start_thread, stop_thread; // count, priority, stack, attributes
    std::vector<uint32_t> stubs;
    std::vector<Export> exports, variables;
    uint32_t description = 0; // the kernel's SceModule about it, once somebody has asked

    bool contains(uint32_t address) const {
        if (info.segments.empty()) return false;
        const uint32_t text = info.segments[0].first;
        return address >= text && address - text < info.text_size + info.data_size + info.bss_size;
    }
};

std::map<uint32_t, Module> g_modules;
uint32_t g_next_module = 0x00500001u; // outside the ranges used for other objects
uint32_t g_program = 0;
bool g_menu_starts = false; // its modules are being loaded
bool g_menu_runs = false;   // they have been
std::unordered_map<uint32_t, Import> g_imports; // by stub address

Module* find_module(uint32_t id) {
    const auto it = g_modules.find(id);
    return it == g_modules.end() ? nullptr : &it->second;
}

/// Id of the module an address belongs to, or 0.
uint32_t module_at(uint32_t address) {
    address &= 0x1FFFFFFFu;
    for (const auto& [id, module] : g_modules) {
        if (module.contains(address)) return id;
    }
    return 0;
}

/// Id of the module that made this call. $pc is the address of its import stub.
uint32_t calling_module(const CpuContext* ctx) {
    const uint32_t id = module_at(ctx->pc);
    return id ? id : g_program;
}

bool kernel_address(uint32_t address) { return (address & 0x80000000u) != 0u; }

/// Runs in place of a loaded module's import stub.
void module_import(CpuContext* ctx) {
    const auto it = g_imports.find(ctx->pc);
    if (it == g_imports.end()) {
        ctx->report_missing_nid("unloaded module", ctx->pc, "");
        return;
    }
    ctx->ll_bit = false;
    if (it->second.provided) {
        ++it->second.provided->calls;
        it->second.provided->handler(ctx);
        ctx->r[0] = 0;
        return;
    }
    const Import import = it->second; // the call may unload the module
    call_guest_import(ctx, import.library.c_str(), import.nid);
}

void link_import(CpuContext* ctx, const std::string& library, uint32_t nid, uint32_t stub) {
    const auto* provided = ctx->nids ? ctx->nids->lookup(library, nid) : nullptr;
    if (provided && (!provided->handler || !provided->implemented)) provided = nullptr;
    g_imports[stub] = {library, nid, provided};
    if (ctx->dispatch_table) ctx->dispatch_table->register_function(stub, &module_import);
}

/// A loaded module's own code for these libraries takes the place of AnyPSP's, for modules that are there already too.
void give_way(CpuContext* ctx, const loader::LoadedElf& elf, bool drivers_too) {
    std::set<std::string> libraries;
    for (const auto& entry : elf.exports) {
        if (entry.library != "root" && (drivers_too || !entry.library.starts_with("sce"))) libraries.insert(entry.library);
    }
    for (const std::string& library : libraries) {
        if (ctx->nids) ctx->nids->set_aside(library);
    }
    for (auto& [stub, import] : g_imports) {
        if (libraries.contains(import.library)) import.provided = nullptr;
    }
}

/// Firmware modules are encrypted, and AnyPSP provides their libraries itself. Loading one only
/// gives an id, so that programs which insist on loading them go on.
uint32_t add_stand_in(std::string name, uint16_t version = 0) {
    const uint32_t id = g_next_module++;
    g_modules[id].info.name = std::move(name);
    g_modules[id].info.version = version;
    return id;
}

/// Some discs hold decrypted copies of firmware modules. AnyPSP's own libraries take their place too:
/// the real ones need drivers and hardware that are not there.
bool provided_module(const CpuContext* ctx, const loader::LoadedElf& elf) {
    if (!ctx->nids) return false;
    std::set<std::string> libraries, working;
    for (const auto& entry : elf.exports) {
        if (entry.library == "root" || entry.is_variable) continue;
        if (!entry.library.starts_with("sce")) return false;
        libraries.insert(entry.library);
        const auto* provided = ctx->nids->lookup(entry.library, entry.nid);
        if (provided && provided->handler && provided->implemented) working.insert(entry.library);
    }
    return !libraries.empty() && libraries == working;
}

/// The modules of the PSP's menu are there for real when a user brings them along, unlike those with drivers.
constexpr std::string_view kMenuModules = "flash0:/vsh/module/";
/// Of the drivers, these only pass on the menu's wishes to others, or keep its settings in files.

struct RecompiledModule {
    uint64_t checksum;
    uint32_t address;
    void (*register_functions)(DispatchTable& table);
};
std::vector<RecompiledModule> g_recompiled;
std::string g_keep_folder;

void keep_module(std::span<const uint8_t> file, uint32_t address, uint64_t checksum) {
    char name[40];
    std::snprintf(name, sizeof(name), "%08X_%016llX.prx", address, static_cast<unsigned long long>(checksum));
    std::error_code error;
    std::filesystem::create_directories(g_keep_folder, error);
    std::ofstream out(std::filesystem::path(g_keep_folder) / name, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    if (!out) std::cerr << "[AnyPSP] Cannot save the module " << name << "\n";
}

/// Finds native code for a module that was just placed at `address`.
void use_recompiled_code(CpuContext* ctx, std::span<const uint8_t> file, uint32_t address, uint32_t size) {
    if (g_recompiled.empty() && g_keep_folder.empty()) return;
    if (ctx->dispatch_table && ctx->dispatch_table->recorder()) {
        ctx->dispatch_table->recorder()->add_module(address, size);
    }
    const uint64_t checksum = code_checksum(file);
    if (!g_keep_folder.empty()) keep_module(file, address, checksum);
    if (!ctx->dispatch_table) return;
    for (const auto& module : g_recompiled) {
        if (module.checksum == checksum && module.address == address) {
            module.register_functions(*ctx->dispatch_table);
            return;
        }
    }
}

/// The address of a variable that a loaded module offers.
std::optional<uint32_t> find_variable(std::string_view library, uint32_t nid) {
    for (const auto& [id, module] : g_modules) {
        for (const Export& entry : module.variables) {
            if (entry.nid == nid && entry.library == library) return entry.address;
        }
        for (const auto& entry : module.info.offered_variables) {
            if (entry.nid == nid && entry.library == library) return entry.address;
        }
    }
    return std::nullopt;
}

/// Gives every module the addresses of variables that others offer. A module can also be there before the one that
/// has its variables: then it gets them when that one is loaded.
void link_variables(CpuContext* ctx) {
    for (auto& [id, module] : g_modules) {
        bool changed = false;
        for (auto& variable : module.info.variables) {
            const auto address = find_variable(variable.library, variable.nid);
            if (!address || *address == variable.linked_to) continue;
            loader::move_variable(variable.uses, *address - variable.linked_to, [&](uint32_t at) { return ctx->mem->read_u32(at); },
                                  [&](uint32_t at, uint32_t word) { ctx->mem->write_u32(at, word); });
            variable.linked_to = *address;
            changed = true;
        }
        if (changed && ctx->dispatch_table && !module.info.segments.empty()) {
            ctx->dispatch_table->check_code(*ctx->mem, module.info.segments[0].first, module.info.text_size);
        }
    }
}

constexpr uint32_t kVolatilePartition = 5;
struct Place {
    uint32_t partition = sysmem::kUserPartition;
    bool high = false;
};

uint32_t place_module(CpuContext* ctx, std::span<const uint8_t> file, loader::LoadedElf& elf, Place place) {
    const uint32_t size = elf.end_address();
    const bool kernel = (elf.module_info.attributes & kKernelModule) != 0;
    const uint32_t partition = kernel ? 1u : place.partition;
    const auto placement = place.high && !kernel ? sysmem::Placement::High : sysmem::Placement::Low;
    const uint32_t base = size ? sysmem::allocate(partition, placement, size) : 0u;
    if (base == 0) return kErrAllocFailed;
    elf.rebase(base);

    const uint32_t id = g_next_module++;
    Module& module = g_modules[id];
    module.block = base;
    module.entry = elf.entry_point;
    module.info.name = elf.module_info.name;
    module.info.attributes = elf.module_info.attributes;
    module.info.version = elf.module_info.version;
    module.info.gp = elf.module_info.gp_value;
    module.info.image_end = elf.end_address();
    const auto sizes = elf.memory_sizes();
    module.info.text_size = sizes.text;
    module.info.data_size = sizes.data;
    module.info.bss_size = sizes.bss;
    for (auto& import : elf.imports) {
        if (!import.is_variable) continue;
        if (const auto address = find_variable(import.library, import.nid)) elf.link_variable(import, *address);
        module.info.variables.push_back({import.library, import.nid, import.linked_to, import.uses});
    }
    for (const auto& segment : elf.segments) {
        module.info.segments.emplace_back(segment.vaddr, segment.memsz);
        ctx->mem->write_block(segment.vaddr, segment.data.data(), segment.data.size());
    }
    module.start = elf.find_module_export("module_start");
    if (!module.start && elf.entry_point != loader::kNoEntryPoint) module.start = elf.entry_point;
    module.stop = elf.find_module_export("module_stop");
    module.start_thread = elf.thread_parameters("module_start_thread_parameter");
    module.stop_thread = elf.thread_parameters("module_stop_thread_parameter");
    use_recompiled_code(ctx, file, base, elf.end_address() - base);
    for (const auto& import : elf.imports) {
        if (import.is_variable) continue;
        link_import(ctx, import.library, import.nid, import.stub_addr);
        module.stubs.push_back(import.stub_addr);
    }
    for (const auto& entry : elf.exports) {
        if (entry.library == "root") continue;
        if (entry.is_variable) {
            module.variables.push_back({entry.library, entry.nid, entry.target_addr});
            continue;
        }
        module.exports.push_back({entry.library, entry.nid, entry.target_addr});
        if (ctx->dispatch_table) ctx->dispatch_table->register_export(entry.library, entry.nid, entry.target_addr);
    }
    return id;
}

constexpr size_t kEncryptedHeader = 0x150;
bool is_encrypted(std::span<const uint8_t> file) {
    return file.size() >= kEncryptedHeader && std::memcmp(file.data(), "~PSP", 4) == 0;
}

/// Loads a file's contents and returns the module id or an error.
uint32_t load_module(CpuContext* ctx, std::span<const uint8_t> file, Place place, bool of_menu = false) {
    // Encrypted modules can have another header around them: "~SCE" and its size.
    if (uint32_t header = 0; file.size() >= 8 && std::memcmp(file.data(), "~SCE", 4) == 0) {
        std::memcpy(&header, file.data() + 4, sizeof(header));
        if (header < 8u || header >= file.size()) return kErrUnsupportedType;
        file = file.subspan(header);
    }
    if (is_encrypted(file)) {
        const char* name = reinterpret_cast<const char*>(file.data()) + 0x0A;
        return add_stand_in(std::string(name, strnlen(name, 28)), static_cast<uint16_t>(file[8] | (file[9] << 8)));
    }
    loader::LoadedElf elf;
    try {
        elf = loader::load_elf_from_memory(file);
    } catch (const std::runtime_error&) {
        return kErrUnsupportedType;
    }
    if (elf.segments.empty() || elf.segments[0].vaddr >= 0x08000000u) return kErrUnsupportedType;
    if (of_menu) {
        give_way(ctx, elf, true);
    } else if (provided_module(ctx, elf)) {
        return add_stand_in(elf.module_info.name, elf.module_info.version);
    } else if (g_menu_runs) {
        // The menu loads more of the firmware. Libraries that are not drivers do all they need by themselves, while
        // AnyPSP only has placeholders for them.
        give_way(ctx, elf, false);
    }
    // Reading takes a while, in which other threads run. The memory is filled at the end.
    guest_delay_us(ctx, 3000 + file.size() / 16);
    const uint32_t id = place_module(ctx, file, elf, place);
    // The menu itself gets all its variables at once, see start_menu_modules().
    if (!g_menu_starts) link_variables(ctx);
    return id;
}

/// Where a SceKernelLMOption wants the module. The PSP's menu puts a part of the internet browser into the volatile memory.
Place wanted_place(CpuContext* ctx, uint32_t options) {
    Place place;
    if (options == 0) return place;
    if (ctx->mem->read_u32(options + 4u) == kVolatilePartition) place.partition = kVolatilePartition;
    place.high = (ctx->mem->read_u32(options + 16u) & 0xFFu) == 1u;
    return place;
}

/// Errors that every loading call checks first. Returns true when there was one.
bool refuse_to_wait(CpuContext* ctx) {
    ctx->r[2] = guest_wait_error();
    return ctx->r[2] != 0;
}

// sceKernelLoadModule(path, flags, options)
void load_module_file(CpuContext* ctx, const std::string& path, uint32_t options);
void sceKernelLoadModule(CpuContext* ctx) {
    if (refuse_to_wait(ctx)) return;
    if (ctx->r[4] == 0 || (kernel_address(ctx->r[4]) && !sysmem::called_from_kernel(ctx))) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    load_module_file(ctx, ctx->mem->read_cstr(ctx->r[4]), ctx->r[6]);
}

// sceUtilityAppletLoadModule(name, 0, options): the PSP's internet browser gets its parts with it. The names are those of
// firmware files, without a folder. Where a PSP looks for them is not documented, so both folders with modules are tried.
void sceUtilityAppletLoadModule(CpuContext* ctx) {
    if (refuse_to_wait(ctx)) return;
    const std::string file = ctx->mem->read_cstr(ctx->r[4]) + ".prx", of_menu = std::string(kMenuModules) + file;
    std::vector<uint8_t> found;
    load_module_file(ctx, vfs_read_file(of_menu, found) == 0 ? of_menu : "flash0:/kd/" + file, ctx->r[6]);
}

void load_module_file(CpuContext* ctx, const std::string& path, uint32_t options) {
    std::vector<uint8_t> file;
    if (const uint32_t error = vfs_read_file(path, file)) {
        // The firmware's own modules are not there to be read.
        ctx->r[2] = path.starts_with("flash0:") ? add_stand_in(path.substr(path.find_last_of("/:") + 1)) : error;
        return;
    }
    ctx->r[2] = load_module(ctx, file, wanted_place(ctx, options), path.starts_with(kMenuModules));
}

// sceKernelLoadModuleByID(file, flags, options)
void sceKernelLoadModuleByID(CpuContext* ctx) {
    if (refuse_to_wait(ctx)) return;
    const uint32_t options = ctx->r[6];
    std::vector<uint8_t> file;
    if (const uint32_t error = vfs_read_rest(static_cast<int32_t>(ctx->r[4]), file)) ctx->r[2] = error;
    else ctx->r[2] = load_module(ctx, file, wanted_place(ctx, options));
}

// sceKernelLoadModuleBufferUsbWlan(size, buffer, flags, options)
void sceKernelLoadModuleBufferUsbWlan(CpuContext* ctx) {
    if (refuse_to_wait(ctx)) return;
    const uint32_t size = ctx->r[4], buffer = ctx->r[5], options = ctx->r[7];
    if (buffer == 0 || (kernel_address(buffer) && !sysmem::called_from_kernel(ctx)) ||
        size > sysmem::user_end() - sysmem::kUserStart) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    std::vector<uint8_t> file(size);
    ctx->mem->read_block(buffer, file.data(), size);
    ctx->r[2] = load_module(ctx, file, wanted_place(ctx, options));
}

// sceKernelLoadModuleBuffer(buffer, size, flags, options), as in JPCSP (ModuleMgrForKernel): the first two are swapped.
void sceKernelLoadModuleBuffer(CpuContext* ctx) {
    std::swap(ctx->r[4], ctx->r[5]);
    sceKernelLoadModuleBufferUsbWlan(ctx);
}

// sceKernelLoadModuleForLoadExec...(kind of program, path, flags, options): with these the kernel loads the next program.
// uOFW (modulemgr_kernel.h) documents the arguments. AnyPSP does not tell the kinds apart.
void load_module_of_kind(CpuContext* ctx) {
    for (uint32_t i = 4; i < 7; ++i) ctx->r[i] = ctx->r[i + 1];
    sceKernelLoadModule(ctx);
}

} // namespace

// sceKernelLoadModuleDNAS(path, key, flags, options): loads what a game has installed for this PSP only, such as its
// updates. As in PPSSPP, a file that is not encrypted loads like any other. Encrypted ones give an error, upon which games
// go on without them; an empty module in their place would be started instead.
void sceKernelLoadModuleDNAS(CpuContext* ctx) {
    constexpr uint32_t kKeySize = 16, kOptionSize = 20;
    constexpr uint32_t kErrFile = 0x80020130u, kErrProtectedHeader = 0x80510204u;
    if (refuse_to_wait(ctx)) return;
    const uint32_t path = ctx->r[4], key = ctx->r[5], options = ctx->r[7];
    const auto readable = [&](uint32_t address, uint32_t size) {
        if (address == 0u || kernel_address(address)) return false;
        try {
            (void)ctx->mem->host_ptr(address, size);
            return true;
        } catch (const MemoryAccessError&) {
            return false;
        }
    };
    if (!readable(path, 1) || !readable(key, kKeySize) || (options != 0u && !readable(options, kOptionSize))) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    std::vector<uint8_t> file;
    if (const uint32_t error = vfs_read_file(ctx->mem->read_cstr(path), file)) ctx->r[2] = error;
    else if (file.empty()) ctx->r[2] = kErrFile;
    else if (file.size() >= 4 && std::memcmp(file.data(), "\0PGD", 4) == 0) ctx->r[2] = kErrProtectedHeader;
    else if (is_encrypted(file) || std::memcmp(file.data(), "~SCE", std::min<size_t>(file.size(), 4)) == 0) ctx->r[2] = kErrUnsupportedType;
    else ctx->r[2] = load_module(ctx, file, wanted_place(ctx, options));
}

namespace {

struct ThreadOptions {
    uint32_t priority = 0x20;
    uint32_t stack_size = 0x40000;
    uint32_t attributes = 0;
};

/// Combines the module's own thread parameters with a SceKernelSMOption. Returns 0 or an error.
uint32_t read_thread_options(CpuContext* ctx, const std::optional<std::array<uint32_t, 4>>& exported, uint32_t options,
                             ThreadOptions& out) {
    constexpr uint32_t kDefault = 0xFFFFFFFFu;
    if (exported) {
        const auto& [count, priority, stack_size, attributes] = *exported; // the count is not looked at
        if (priority != kDefault) out.priority = priority;
        if (stack_size != kDefault && stack_size != 0) out.stack_size = stack_size;
        if (attributes != kDefault) out.attributes = attributes;
    }
    if (options == 0) return 0;
    constexpr uint32_t kOptionSize = 0x14;
    if (compiled_sdk_version() != 0 && ctx->mem->read_u32(options) != kOptionSize) return kErrIllegalSize;
    const uint32_t partition = ctx->mem->read_u32(options + 4u);
    const uint32_t stack_size = ctx->mem->read_u32(options + 8u);
    const uint32_t priority = ctx->mem->read_u32(options + 12u);
    const uint32_t attributes = ctx->mem->read_u32(options + 16u);
    constexpr uint32_t kAllowedAttributes = 0x00706000u;
    if (partition != 0 && partition != 5 && sysmem::check_user_partition(partition, kErrIllegalPartition) != 0) {
        return kErrIllegalPartition;
    }
    if (attributes & ~kAllowedAttributes) return kErrError;
    if (stack_size != 0) out.stack_size = stack_size;
    if (priority != 0) out.priority = priority;
    if (attributes != 0) out.attributes = attributes;
    return 0;
}

/// Runs module_start or module_stop on a thread of its own and waits for it.
uint32_t run_module_function(CpuContext* ctx, const Module& module, bool start, uint32_t function, uint32_t arg_size,
                             uint32_t args, uint32_t options, int32_t& result) {
    ThreadOptions thread;
    const auto& exported = start ? module.start_thread : module.stop_thread;
    if (const uint32_t error = read_thread_options(ctx, exported, options, thread)) return error;
    const uint32_t outcome = run_guest_thread_and_wait(ctx,
                                     {start ? "SceModmgrStart" : "SceModmgrStop", function, thread.priority,
                                      thread.stack_size, thread.attributes, module.info.gp},
                                     arg_size, args, result);
    // Modules of translations and cheats change the program without telling the caches.
    if (start && ctx->dispatch_table) ctx->dispatch_table->check_code(*ctx->mem);
    return outcome;
}

/// What changes in the kernel's SceModules: the next one in the list and the state, in the numbers of uOFW
/// (modulemgr.c). Modules that nobody has asked about yet are not in the list.
void update_descriptions(CpuContext* ctx) {
    constexpr uint32_t kUserModule = 0x100;
    uint32_t next = 0;
    for (auto it = g_modules.rbegin(); it != g_modules.rend(); ++it) {
        const Module& module = it->second;
        if (module.description == 0u) continue;
        const uint32_t state = module.state == State::Loaded ? 3u : module.state == State::Started ? 5u : 7u;
        const bool user = (module.info.attributes & kKernelModule) == 0u;
        ctx->mem->write_u32(module.description, next);
        ctx->mem->write_u32(module.description + 0x24u, state | (user ? kUserModule : 0u));
        next = module.description;
    }
}

void remove_module(CpuContext* ctx, uint32_t id) {
    Module& module = g_modules.at(id);
    for (const uint32_t stub : module.stubs) {
        g_imports.erase(stub);
        if (ctx->dispatch_table) ctx->dispatch_table->remove_function(stub);
    }
    for (const Export& entry : module.exports) {
        if (ctx->dispatch_table) ctx->dispatch_table->remove_export(entry.library, entry.nid, entry.address);
    }
    if (module.block != 0) {
        if (ctx->dispatch_table) {
            ctx->dispatch_table->remove_code(module.block, module.info.image_end - module.block);
            if (auto* const recorder = ctx->dispatch_table->recorder()) recorder->remove_module(module.block);
        }
        // The kernel overwrites the memory: code with break instructions, data with ones.
        const uint32_t text_end = module.block + module.info.text_size;
        for (uint32_t at = module.block; at + 4u <= module.info.image_end; at += 4u) {
            ctx->mem->write_u32(at, at < text_end ? kBreakInstruction : 0xFFFFFFFFu);
        }
        sysmem::release(module.block);
    }
    const uint32_t description = module.description;
    g_modules.erase(id);
    if (description == 0u) return;
    update_descriptions(ctx);
    sysmem::release(description);
}

bool bad_status_pointer(uint32_t address) { return kernel_address(address); }

// sceKernelStartModule(id, argument size, arguments, status, options)
void sceKernelStartModule(CpuContext* ctx) {
    if (refuse_to_wait(ctx)) return;
    const uint32_t id = ctx->r[4], arg_size = ctx->r[5], args = ctx->r[6], status = ctx->r[7], options = ctx->r[8];
    Module* module = find_module(id);
    if (!module) {
        ctx->r[2] = kErrUnknownModule;
        return;
    }
    if (bad_status_pointer(status)) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    if (module->state != State::Loaded) {
        ctx->r[2] = kErrError;
        return;
    }
    int32_t result = 0;
    if (module->start) {
        if (const uint32_t error = run_module_function(ctx, *module, true, *module->start, arg_size, args, options, result)) {
            ctx->r[2] = error;
            return;
        }
    }
    if (status != 0) ctx->mem->write_u32(status, static_cast<uint32_t>(result));
    if (result == 0) {
        if ((module = find_module(id)) != nullptr) module->state = State::Started;
        ctx->r[2] = id;
        return;
    }
    // Any other value means that the module does not stay.
    if (find_module(id)) remove_module(ctx, id);
    ctx->r[2] = result == 1 ? 0u : static_cast<uint32_t>(result);
}

/// Returns 0 when the module has stopped, otherwise an error.
uint32_t stop_module(CpuContext* ctx, uint32_t id, uint32_t arg_size, uint32_t args, uint32_t status, uint32_t options) {
    Module* module = find_module(id);
    if (!module) return kErrUnknownModule;
    if (bad_status_pointer(status)) return kErrIllegalAddress;
    if (module->state == State::Loaded) return kErrNotStarted;
    if (module->state == State::Stopped) return kErrAlreadyStopped;
    int32_t result = 0;
    if (module->stop) {
        if (const uint32_t error = run_module_function(ctx, *module, false, *module->stop, arg_size, args, options, result)) {
            return error;
        }
        guest_delay_us(ctx, 1000);
        if (status != 0) ctx->mem->write_u32(status, static_cast<uint32_t>(result));
    }
    if (result < 0) return static_cast<uint32_t>(result);
    if (result == 1) return kErrCannotStop;
    if (result != 0) return static_cast<uint32_t>(result);
    if ((module = find_module(id)) != nullptr) module->state = State::Stopped;
    return 0;
}

// sceKernelStopModule(id, argument size, arguments, status, options)
void sceKernelStopModule(CpuContext* ctx) {
    if (refuse_to_wait(ctx)) return;
    ctx->r[2] = stop_module(ctx, ctx->r[4], ctx->r[5], ctx->r[6], ctx->r[7], ctx->r[8]);
}

void sceKernelUnloadModule(CpuContext* ctx) {
    if (refuse_to_wait(ctx)) return;
    const uint32_t id = ctx->r[4];
    const Module* module = find_module(id);
    if (!module) {
        ctx->r[2] = kErrUnknownModule;
        return;
    }
    if (module->state == State::Started) {
        ctx->r[2] = kErrNotRemovable;
        return;
    }
    guest_delay_us(ctx, 300);
    if (find_module(id)) remove_module(ctx, id);
    ctx->r[2] = id;
}

/// Stops and unloads the calling module and ends the calling thread. Returns only on failure.
void stop_unload_self(CpuContext* ctx, uint32_t exit_code, uint32_t arg_size, uint32_t args, uint32_t status,
                      uint32_t options) {
    if (refuse_to_wait(ctx)) return;
    const uint32_t id = calling_module(ctx);
    if (id == g_program) {
        exit_guest_program(ctx, exit_code);
        return;
    }
    if (const uint32_t error = stop_module(ctx, id, arg_size, args, status, options)) {
        ctx->r[2] = kernel_address(error) ? error : kErrNotRemovable;
        return;
    }
    if (find_module(id)) remove_module(ctx, id);
    exit_guest_thread(ctx, exit_code);
}

// sceKernelSelfStopUnloadModule(exit code, argument size, arguments)
void sceKernelSelfStopUnloadModule(CpuContext* ctx) { stop_unload_self(ctx, ctx->r[4], ctx->r[5], ctx->r[6], 0u, 0u); }
// sceKernelStopUnloadSelfModule(argument size, arguments, status, options)
void sceKernelStopUnloadSelfModule(CpuContext* ctx) {
    stop_unload_self(ctx, 0u, ctx->r[4], ctx->r[5], ctx->r[6], ctx->r[7]);
}
// sceKernelStopUnloadSelfModuleWithStatus(exit code, argument size, arguments, status, options)
void sceKernelStopUnloadSelfModuleWithStatus(CpuContext* ctx) {
    stop_unload_self(ctx, ctx->r[4], ctx->r[5], ctx->r[6], ctx->r[7], ctx->r[8]);
}

void sceKernelGetModuleId(CpuContext* ctx) { ctx->r[2] = calling_module(ctx); }

void sceKernelGetModuleIdByAddress(CpuContext* ctx) {
    if (kernel_address(ctx->r[4])) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    const uint32_t id = module_at(ctx->r[4]);
    ctx->r[2] = id ? id : kErrUnknownModule;
}

void sceKernelGetModuleGPByAddress(CpuContext* ctx) {
    const uint32_t out = ctx->r[5];
    if (kernel_address(ctx->r[4]) || out == 0 || kernel_address(out)) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    const uint32_t id = module_at(ctx->r[4]);
    if (id) ctx->mem->write_u32(out, g_modules.at(id).info.gp);
    ctx->r[2] = id ? 0u : kErrUnknownModule;
}

// The kernel's own ways to find a module, as documented by uOFW (queryModule.c, module.c).
void sceKernelSearchModuleByName(CpuContext* ctx) {
    const uint32_t name = ctx->r[4];
    ctx->r[2] = kErrUnknownModule;
    if (kernel_address(name) && !sysmem::called_from_kernel(ctx)) ctx->r[2] = kErrIllegalAddress;
    if (ctx->r[2] != kErrUnknownModule || name == 0) return;
    const std::string wanted = ctx->mem->read_cstr(name, 64);
    for (const auto& [id, module] : g_modules) {
        if (module.info.name == wanted) ctx->r[2] = id; // the newest one
    }
}
void sceKernelSearchModuleByAddress(CpuContext* ctx) {
    const uint32_t id = module_at(ctx->r[4]);
    ctx->r[2] = id ? id : kErrUnknownModule;
}
void sceKernelGetModuleGPByAddressForKernel(CpuContext* ctx) {
    const uint32_t id = module_at(ctx->r[4]);
    ctx->r[2] = id ? g_modules.at(id).info.gp : 0u;
}

/// The address of the kernel's SceModule about a module, or 0 when there is no such module. Its layout is that of uOFW
/// (loadcore.h), which is also the one in the PSPSDK and JPCSP. Kernel programs read it and follow its list. What AnyPSP
/// does not know stays 0: the second id, the thread, the ids of the memory and the tables of libraries.
uint32_t describe_module(CpuContext* ctx, uint32_t wanted) {
    constexpr uint32_t kBytes = 228, kKernelPartition = 1, kNotSet = 0xFFFFFFFFu;
    if (!find_module(wanted)) return 0u;
    for (auto& [id, module] : g_modules) {
        if (module.description != 0u) continue;
        // At the end, so that modules of the kernel still get the addresses that they had before.
        module.description = sysmem::allocate(kKernelPartition, sysmem::Placement::High, kBytes);
        if (module.description == 0u) return 0u;
        const ProgramInfo& info = module.info;
        const uint32_t segments = static_cast<uint32_t>(std::min<size_t>(info.segments.size(), 4));
        std::array<uint8_t, kBytes> out{};
        const auto put = [&out](uint32_t offset, std::initializer_list<uint32_t> values) {
            for (const uint32_t value : values) {
                std::memcpy(out.data() + offset, &value, sizeof(value));
                offset += 4u;
            }
        };
        put(0x04, {info.attributes | static_cast<uint32_t>(info.version) << 16});
        std::memcpy(out.data() + 0x08, info.name.data(), std::min<size_t>(info.name.size(), 27));
        put(0x2C, {id});
        put(0x50, {module.start.value_or(kNotSet), module.stop.value_or(kNotSet), kNotSet, kNotSet, kNotSet});
        put(0x64, {module.entry, info.gp, segments ? info.segments[0].first : 0u});
        put(0x70, {info.text_size, info.data_size, info.bss_size, segments});
        for (uint32_t i = 0; i < segments; ++i) {
            put(0x80 + i * 4, {info.segments[i].first});
            put(0x90 + i * 4, {info.segments[i].second});
        }
        uint32_t offset = 0xB0; // priority, stack size and attributes of the threads for start, stop and restart
        for (const auto& thread : {module.start_thread, module.stop_thread, decltype(module.stop_thread){}}) {
            if (thread) put(offset, {(*thread)[1], (*thread)[2], (*thread)[3]});
            else put(offset, {kNotSet, kNotSet, kNotSet});
            offset += 12u;
        }
        ctx->mem->write_block(module.description, out.data(), out.size());
    }
    update_descriptions(ctx);
    return g_modules.at(wanted).description;
}

// LoadCoreForKernel, as documented by uOFW (loadcore/module.c): these give the address of a SceModule, or 0.
void sceKernelFindModuleByName(CpuContext* ctx) {
    uint32_t found = 0;
    if (ctx->r[4] != 0u) {
        const std::string name = ctx->mem->read_cstr(ctx->r[4], 64);
        for (const auto& [id, module] : g_modules) {
            if (module.info.name == name) found = id; // the newest one
        }
    }
    ctx->r[2] = describe_module(ctx, found);
}
void sceKernelFindModuleByAddress(CpuContext* ctx) { ctx->r[2] = describe_module(ctx, module_at(ctx->r[4])); }
void sceKernelFindModuleByUID(CpuContext* ctx) { ctx->r[2] = describe_module(ctx, ctx->r[4]); }

void sceKernelModuleCount(CpuContext* ctx) { ctx->r[2] = static_cast<uint32_t>(g_modules.size()); }

/// Writes the ids of as many modules as fit and returns their number.
uint32_t write_module_ids(CpuContext* ctx, uint32_t out, uint32_t room, bool only_user) {
    uint32_t written = 0;
    for (const auto& [id, module] : g_modules) {
        if (written >= room) break;
        if (only_user && (module.info.attributes & kKernelModule) != 0u) continue;
        ctx->mem->write_u32(out + written++ * 4u, id);
    }
    return written;
}

// sceKernelGetModuleList(size in bytes, ids) of the PSPSDK (psploadcore.h)
void sceKernelGetModuleList(CpuContext* ctx) {
    write_module_ids(ctx, ctx->r[5], ctx->r[4] / 4u, false);
    ctx->r[2] = 0u;
}

// sceKernelGetModuleIdListForKernel(ids, size in bytes, count, only modules for programs)
void sceKernelGetModuleIdListForKernel(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], count = ctx->r[6];
    if (out == 0u || count == 0u) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    ctx->mem->write_u32(count, write_module_ids(ctx, out, ctx->r[5] / 4u, ctx->r[7] != 0u));
    ctx->r[2] = 0u;
}

// sceKernelGetModuleListWithAlloc(count): the id of a new block of memory with the ids, which the caller frees
void sceKernelGetModuleListWithAlloc(CpuContext* ctx) {
    constexpr uint32_t kKernelPartition = 1;
    const uint32_t count = ctx->r[4], modules = static_cast<uint32_t>(g_modules.size());
    if (count == 0u) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    ctx->mem->write_u32(count, modules);
    const uint32_t list = sysmem::allocate(kKernelPartition, sysmem::Placement::High, modules * 4u);
    if (list != 0u) write_module_ids(ctx, list, modules, false);
    ctx->r[2] = list != 0u ? sysmem::block_at(kKernelPartition, list) : kErrAllocFailed;
}

// sceKernelCheckTextSegment(): whether the code is still what was loaded. uOFW (modulemgr.c) says yes as long as no module
// has asked for a checksum of its code. AnyPSP does not read that wish, so it always says yes.
void sceKernelCheckTextSegment(CpuContext* ctx) { ctx->r[2] = 1u; }

// The kernel asks the driver of protected programs for the key of a file. As documented by uOFW (modulemgr.c).
uint32_t g_module_key_function = 0;
void sceKernelSetNpDrmGetModuleKeyFunction(CpuContext* ctx) {
    g_module_key_function = ctx->r[4];
    ctx->r[2] = 0u;
}
void sceKernelNpDrmGetModuleKey(CpuContext* ctx) {
    if (ctx->r[5] == 0u || ctx->r[6] == 0u) ctx->r[2] = kErrIllegalAddress;
    else if (g_module_key_function == 0u) ctx->r[2] = kErrError;
    else ctx->r[2] = call_guest_function(ctx, g_module_key_function, {ctx->r[4], ctx->r[5], ctx->r[6]}).first;
    if (static_cast<int32_t>(ctx->r[2]) > 0) ctx->r[2] = 0u;
}

// sceKernelSetBootCallbackLevel(function, flags, result): once the system has started, the kernel calls the function right
// away, as documented by uOFW (loadcore.c).
void sceKernelSetBootCallbackLevel(CpuContext* ctx) {
    const uint32_t result = ctx->r[6];
    const uint32_t value = call_guest_function(ctx, ctx->r[4], {1u, 0u, 0u}).first;
    if (result != 0u) ctx->mem->write_u32(result, value);
    ctx->r[2] = 0u;
}

// sceKernelGetModuleIdList(ids, size in bytes, count)
void sceKernelGetModuleIdList(CpuContext* ctx) {
    const uint32_t out = ctx->r[4], count = ctx->r[6];
    const int32_t size = static_cast<int32_t>(ctx->r[5]);
    if (out == 0 || kernel_address(out) || size < 0 || count == 0 || kernel_address(count)) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    uint32_t written = 0;
    for (const auto& [id, module] : g_modules) {
        if (written * 4u >= static_cast<uint32_t>(size)) break;
        ctx->mem->write_u32(out + written++ * 4u, id);
    }
    ctx->mem->write_u32(count, static_cast<uint32_t>(g_modules.size()));
    ctx->r[2] = 0;
}

// sceKernelQueryModuleInfo(id, SceKernelModuleInfo*)
void sceKernelQueryModuleInfo(CpuContext* ctx) {
    constexpr uint32_t kShortSize = 0x40, kFullSize = 0x60;
    const uint32_t out = ctx->r[5];
    if (out == 0 || kernel_address(out)) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    const Module* module = find_module(ctx->r[4]);
    if (!module) {
        ctx->r[2] = kErrUnknownModule;
        return;
    }
    const uint32_t size = ctx->mem->read_u32(out);
    if (compiled_sdk_version() != 0 && size != kShortSize && size != kFullSize) {
        ctx->r[2] = kErrIllegalSize;
        return;
    }
    const ProgramInfo& info = module->info;
    const uint32_t segments = static_cast<uint32_t>(std::min<size_t>(info.segments.size(), 4));
    ctx->mem->write_u32(out + 4u, segments);
    for (uint32_t i = 0; i < 4; ++i) {
        ctx->mem->write_u32(out + 8u + i * 4u, i < segments ? info.segments[i].first : 0u);
        ctx->mem->write_u32(out + 24u + i * 4u, i < segments ? info.segments[i].second : 0u);
    }
    ctx->mem->write_u32(out + 40u, module->entry);
    ctx->mem->write_u32(out + 44u, info.gp);
    ctx->mem->write_u32(out + 48u, segments ? info.segments[0].first : 0u);
    ctx->mem->write_u32(out + 52u, info.text_size);
    ctx->mem->write_u32(out + 56u, info.data_size);
    ctx->mem->write_u32(out + 60u, info.bss_size);
    if (size == kFullSize) {
        ctx->mem->write_u32(out + 64u, info.attributes | (static_cast<uint32_t>(info.version) << 16));
        std::array<char, 28> name{};
        std::copy_n(info.name.begin(), std::min(info.name.size(), name.size() - 1), name.begin());
        ctx->mem->write_block(out + 68u, name.data(), name.size());
    }
    ctx->r[2] = 0;
}

} // namespace

void add_recompiled_module(uint64_t checksum, uint32_t address, void (*register_functions)(DispatchTable& table)) {
    g_recompiled.push_back({checksum, address, register_functions});
}

void sceKernelGetUserLevel(CpuContext* ctx) {
    const Module* const program = find_module(g_program);
    ctx->r[2] = program ? program->info.attributes >> 9 & 7u : 0u;
}

void kuKernelFindModuleByName(CpuContext* ctx) {
    constexpr uint32_t kBytes = 0x9C, kBadArguments = 0xFFFFFFFFu, kNotLoaded = 0xFFFFFFFEu;
    ctx->r[2] = kBadArguments;
    if (ctx->r[4] == 0 || ctx->r[5] == 0) return;
    std::array<uint8_t, kBytes> out{};
    const auto put = [&out](uint32_t offset, uint32_t value) { std::memcpy(out.data() + offset, &value, sizeof(value)); };
    try {
        const std::string name = ctx->mem->read_cstr(ctx->r[4], 64);
        const auto found = std::find_if(g_modules.begin(), g_modules.end(),
                                        [&](const auto& entry) { return entry.second.info.name == name; });
        if (found == g_modules.end()) {
            ctx->r[2] = kNotLoaded;
            return;
        }
        const ProgramInfo& info = found->second.info;
        const uint32_t segments = static_cast<uint32_t>(std::min<size_t>(info.segments.size(), 4));
        // The address of the next module (+0) and the tables of its libraries (+0x40) stay 0.
        put(0x04, info.attributes | static_cast<uint32_t>(info.version) << 16);
        std::memcpy(out.data() + 0x08, info.name.data(), std::min<size_t>(info.name.size(), 27));
        put(0x2C, found->first);
        put(0x60, found->second.entry);
        put(0x64, info.gp);
        put(0x68, segments ? info.segments[0].first : 0u);
        put(0x6C, info.text_size);
        put(0x70, info.data_size);
        put(0x74, info.bss_size);
        put(0x78, segments);
        for (uint32_t i = 0; i < segments; ++i) {
            put(0x7C + i * 4, info.segments[i].first);
            put(0x8C + i * 4, info.segments[i].second);
        }
        ctx->mem->write_block(ctx->r[5], out.data(), out.size());
        ctx->r[2] = 0;
    } catch (const MemoryAccessError&) {
        ctx->r[2] = kBadArguments;
    }
}

void keep_modules(const std::string& folder) { g_keep_folder = folder; }

bool module_loaded(std::string_view name) {
    return std::any_of(g_modules.begin(), g_modules.end(),
                       [&](const auto& entry) { return entry.second.info.name.starts_with(name); });
}

std::optional<uint16_t> loaded_module_version(std::string_view name) {
    for (const auto& [id, module] : g_modules) {
        if (module.info.version != 0u && module.info.name.starts_with(name)) return module.info.version;
    }
    return std::nullopt;
}

void start_menu_modules(CpuContext* ctx, const ProgramInfo& program) {
    if (program.name != "vsh_module") return;
    set_disc_in_drive(vfs_has_disc());
    vfs_drop_empty_program_folder();
    const auto read = [](const std::string& path) {
        std::vector<uint8_t> file;
        if (vfs_read_file(path, file) != 0) throw std::runtime_error("The PSP's menu needs " + path + " from your own PSP");
        return file;
    };
    if (ctx->dispatch_table) ctx->dispatch_table->go_on_without_missing();
    g_menu_starts = true;
    for (const std::string& name : loader::menu_modules(read("flash0:/kd/pspbtcnf.bin"))) {
        const std::string path = "flash0:" + name;
        const uint32_t id = load_module(ctx, read(path), Place{}, true);
        Module* const module = find_module(id);
        if (!module || module->block == 0) throw std::runtime_error(path + " cannot be loaded. Is it still encrypted?");
        int32_t result = 0;
        if (module->start && run_module_function(ctx, *module, true, *module->start, 0, 0, 0, result) == 0 && result == 0) {
            g_modules.at(id).state = State::Started;
        }
    }
    g_menu_starts = false;
    g_menu_runs = true;
    link_variables(ctx);
    if (ctx->dispatch_table) ctx->dispatch_table->check_code(*ctx->mem);
}

uint32_t program_number() { return g_program; }

void load_module_stand_in(CpuContext* ctx) { ctx->r[2] = add_stand_in("unknown"); }

void list_provided_modules(std::span<const std::string_view> names) {
    for (const std::string_view name : names) {
        const bool there = std::any_of(g_modules.begin(), g_modules.end(),
                                       [&](const auto& entry) { return entry.second.info.name == name; });
        if (!there) g_modules.at(add_stand_in(std::string(name))).state = State::Started;
    }
}

void unlist_provided_modules(CpuContext* ctx, std::span<const std::string_view> names) {
    std::vector<uint32_t> ids;
    for (const auto& [id, module] : g_modules) {
        const bool named = std::find(names.begin(), names.end(), module.info.name) != names.end();
        if (named && module.block == 0u && id != g_program) ids.push_back(id);
    }
    for (const uint32_t id : ids) remove_module(ctx, id);
}

void reset_modules(CpuContext* ctx, uint32_t entry, const ProgramInfo& program) {
    for (const auto& [stub, import] : g_imports) {
        if (ctx->dispatch_table) ctx->dispatch_table->remove_function(stub);
    }
    g_imports.clear();
    g_modules.clear();
    g_module_key_function = 0;
    g_program = g_next_module++;
    Module& module = g_modules[g_program];
    module.info = program;
    module.state = State::Started;
    module.entry = entry;
    for (const auto& import : program.imports) link_import(ctx, import.library, import.nid, import.stub);
}

void register_kernel_modules(nid::NidRegistry& reg) {
    reg.register_handler("LoadCoreForKernel", 0xCF8A41B1u, "sceKernelFindModuleByName", &sceKernelFindModuleByName, true);
    reg.register_handler("LoadCoreForKernel", 0xFB8AE27Du, "sceKernelFindModuleByAddress", &sceKernelFindModuleByAddress, true);
    reg.register_handler("LoadCoreForKernel", 0xCCE4A157u, "sceKernelFindModuleByUID", &sceKernelFindModuleByUID, true);
    reg.register_handler("LoadCoreForKernel", 0xF32A2940u, "sceKernelModuleFromUID", &sceKernelFindModuleByUID, true);
    reg.register_handler("LoadCoreForKernel", 0x52A86C21u, "sceKernelGetModuleFromUID", &sceKernelFindModuleByUID, true);
    reg.register_handler("LoadCoreForKernel", 0x82CE54EDu, "sceKernelModuleCount", &sceKernelModuleCount, true);
    reg.register_handler("LoadCoreForKernel", 0xC0584F0Cu, "sceKernelGetModuleList", &sceKernelGetModuleList, true);
    reg.register_handler("LoadCoreForKernel", 0x05D915DBu, "sceKernelGetModuleIdListForKernel",
                         &sceKernelGetModuleIdListForKernel, true);
    reg.register_handler("LoadCoreForKernel", 0x929B5C69u, "sceKernelGetModuleListWithAlloc",
                         &sceKernelGetModuleListWithAlloc, true);
    reg.register_handler("LoadCoreForKernel", 0x616FCCCDu, "sceKernelSetBootCallbackLevel", &sceKernelSetBootCallbackLevel, true);

    // uOFW's modulemgr_kernel.h: sceKernelLoadModuleBufferMs and ...App take (size, buffer, flags, options) like the one for
    // USB and WLAN. They differ in which programs may call them.
    reg.register_handler("ModuleMgrForUser", 0x1196472Eu, "sceKernelLoadModuleBufferMs",
                         &sceKernelLoadModuleBufferUsbWlan, true);
    reg.register_handler("ModuleMgrForUser", 0x24EC0641u, "sceKernelLoadModuleBufferApp",
                         &sceKernelLoadModuleBufferUsbWlan, true);
    reg.register_handler("ModuleMgrForUser", 0xFEF27DC1u, "sceKernelLoadModuleDNAS", &sceKernelLoadModuleDNAS, true);
    reg.register_handler("ModuleMgrForUser", 0xCDE1C1FEu, "sceKernelCheckTextSegment", &sceKernelCheckTextSegment, true);

    reg.register_handler("ModuleMgrForKernel", 0xBA889C07u, "sceKernelLoadModuleBuffer", &sceKernelLoadModuleBuffer, true);
    reg.register_handler("ModuleMgrForKernel", 0xF0CAC59Eu, "sceKernelLoadModuleBufferVSH",
                         &sceKernelLoadModuleBufferUsbWlan, true);
    reg.register_handler("ModuleMgrForKernel", 0x4E62C48Au, "sceKernelLoadModuleBufferForKernel",
                         &sceKernelLoadModuleBufferUsbWlan, true);
    reg.register_handler("ModuleMgrForKernel", 0xEF7A7F02u, "sceKernelLoadModuleBufferBootInitBtcnf",
                         &sceKernelLoadModuleBufferUsbWlan, true);
    reg.register_handler("ModuleMgrForKernel", 0x91B87FAEu, "sceKernelLoadModuleVSHByID", &sceKernelLoadModuleByID, true);
    reg.register_handler("ModuleMgrForKernel", 0xAB77DC5Au, "sceKernelLoadModuleBootInitConfig", &sceKernelLoadModule, true);
    reg.register_handler("ModuleMgrForKernel", 0xA1A78C58u, "sceKernelLoadModuleForLoadExecVSHDisc", &sceKernelLoadModule, true);
    reg.register_handler("ModuleMgrForKernel", 0x896C15B6u, "sceKernelLoadModuleForLoadExecVSHDiscUpdater",
                         &sceKernelLoadModule, true);
    reg.register_handler("ModuleMgrForKernel", 0x6DE9FF11u, "sceKernelLoadModuleForLoadExecForUser", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0x853A6C16u, "sceKernelLoadModuleForLoadExecVSHDiscEmu", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0x6723BBFFu, "sceKernelLoadModuleForLoadExecVSHMs1", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0x49C5B9E1u, "sceKernelLoadModuleForLoadExecVSHMs2", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0xECC2EAA9u, "sceKernelLoadModuleForLoadExecVSHMs3", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0xF07E1A2Fu, "sceKernelLoadModuleForLoadExecVSHMs4", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0x0CE03872u, "sceKernelLoadModuleForLoadExecVSHMs5", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0xE8422026u, "sceKernelLoadModuleForLoadExecVSHMs6", &load_module_of_kind, true);
    reg.register_handler("ModuleMgrForKernel", 0xA40EC254u, "sceKernelSetNpDrmGetModuleKeyFunction",
                         &sceKernelSetNpDrmGetModuleKeyFunction, true);
    reg.register_handler("ModuleMgrForKernel", 0xC3DDABEFu, "sceKernelNpDrmGetModuleKey", &sceKernelNpDrmGetModuleKey, true);
}

void register_module_manager(nid::NidRegistry& reg) {
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModule", &sceKernelLoadModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleByID", &sceKernelLoadModuleByID, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleMs", &sceKernelLoadModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelLoadModuleBufferUsbWlan", &sceKernelLoadModuleBufferUsbWlan, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelStartModule", &sceKernelStartModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelStopModule", &sceKernelStopModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelUnloadModule", &sceKernelUnloadModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelSelfStopUnloadModule", &sceKernelSelfStopUnloadModule, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelStopUnloadSelfModule", &sceKernelStopUnloadSelfModule, true);
    reg.register_handler("ModuleMgrForUser", 0xF2D8D1B4u, "sceKernelLoadModuleNpDrm", &sceKernelLoadModule, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelLoadModule", &sceKernelLoadModule, true);
    reg.register_handler("ModuleMgrForKernel", 0x939E4270u, "sceKernelLoadModuleForKernel", &sceKernelLoadModule, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelLoadModuleVSH", &sceKernelLoadModule, true);
    reg.register_handler("sceUtility_private", 0x048BFC46u, "sceUtilityAppletLoadModule", &sceUtilityAppletLoadModule, true);
    reg.register_handler("sceUtility_private", 0x78A2FE0Cu, "sceUtilityAppletUnloadModule", &sceKernelUnloadModule, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelStartModule", &sceKernelStartModule, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelUnloadModule", &sceKernelUnloadModule, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelSelfStopUnloadModule", &sceKernelSelfStopUnloadModule, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelStopUnloadSelfModule", &sceKernelStopUnloadSelfModule, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelGetModuleIdList", &sceKernelGetModuleIdList, true);
    reg.register_by_name("ModuleMgrForKernel", "sceKernelQueryModuleInfo", &sceKernelQueryModuleInfo, true);
    reg.register_handler("ModuleMgrForKernel", 0x04B7BD22u, "sceKernelSearchModuleByName", &sceKernelSearchModuleByName, true);
    reg.register_handler("ModuleMgrForKernel", 0x54D9E02Eu, "sceKernelSearchModuleByAddress", &sceKernelSearchModuleByAddress, true);
    reg.register_handler("LoadCoreForKernel", 0xA6D40F56u, "sceKernelGetModuleGPByAddressForKernel",
                         &sceKernelGetModuleGPByAddressForKernel, true);
    // The published NID; it is not the hash of this name.
    reg.register_handler("ModuleMgrForUser", 0x8F2DF740u, "sceKernelStopUnloadSelfModuleWithStatus",
                         &sceKernelStopUnloadSelfModuleWithStatus, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleId", &sceKernelGetModuleId, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleIdByAddress", &sceKernelGetModuleIdByAddress, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleGPByAddress", &sceKernelGetModuleGPByAddress, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelGetModuleIdList", &sceKernelGetModuleIdList, true);
    reg.register_by_name("ModuleMgrForUser", "sceKernelQueryModuleInfo", &sceKernelQueryModuleInfo, true);
}

} // namespace anypsp::prx

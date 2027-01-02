#include "libs/prx/sceKernel/load_exec.hpp"

#include "libs/nid/nid_registry.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"
#include "loader/elf_loader.hpp"
#include "loader/program_file.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace anypsp::prx {
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kErrIllegalContext = 0x80020064u, kErrIllegalAddress = 0x800200D3u;
constexpr uint32_t kErrUnsupportedType = 0x80020148u;
constexpr uint32_t kProgramBase = 0x08804000u;
constexpr uint32_t kMostArguments = 0x1000u;
constexpr const char* kMenu = "flash0:/vsh/module/vshmain.prx";

std::string g_request_file; // where the next request goes, for the process that waits
std::optional<StartRequest> g_request, g_next;

/// Reads a program from the PSP's drives. The PSP can decrypt the one that starts a disc, and AnyPSP cannot: it takes the
/// readable one that open_program() finds for the image. Returns an error of sceIo; throws std::runtime_error.
uint32_t read_program(const std::string& path, loader::ProgramFile& out) {
    std::vector<uint8_t> file;
    if (const uint32_t error = vfs_read_file(path, file)) return error;
    try {
        out = loader::open_program(file);
    } catch (const std::runtime_error&) {
        const std::string image = vfs_disc_image();
        std::string name = vfs_full_path(path);
        for (char& c : name) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        if (image.empty() || !name.ends_with(":/PSP_GAME/SYSDIR/EBOOT.BIN") || !name.starts_with("DISC0")) throw;
        out = loader::open_program(fs::path(std::u8string(image.begin(), image.end())));
    }
    return 0;
}

/// The file of a request: this, the path, the arguments of the menu, the disc image, and the arguments of the program.
struct RequestHeader {
    uint64_t checksum, menu_checksum;
    uint32_t path_size, menu_size, vblanks, disc_size;
};

bool write_request(const std::string& file, const StartRequest& request) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    const std::string disc = vfs_disc_image();
    const RequestHeader header{request.checksum, request.menu_checksum, static_cast<uint32_t>(request.path.size()),
                               static_cast<uint32_t>(request.menu_arguments.size()),
                               (g_request ? g_request->vblanks : 0u) + display_vblanks(), static_cast<uint32_t>(disc.size())};
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    out.write(request.path.data(), header.path_size);
    out.write(reinterpret_cast<const char*>(request.menu_arguments.data()), header.menu_size);
    out.write(disc.data(), header.disc_size);
    out.write(reinterpret_cast<const char*>(request.arguments.data()),
              static_cast<std::streamsize>(request.arguments.size()));
    out.close();
    return !out.fail();
}

std::optional<StartRequest> read_request(const std::string& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    StartRequest request;
    RequestHeader header{};
    if (data.size() < sizeof(header)) return std::nullopt;
    std::memcpy(&header, data.data(), sizeof(header));
    if (uint64_t{header.path_size} + header.menu_size + header.disc_size > data.size() - sizeof(header)) return std::nullopt;
    request.checksum = header.checksum;
    request.menu_checksum = header.menu_checksum;
    request.vblanks = header.vblanks;
    request.path = data.substr(sizeof(header), header.path_size);
    const auto menu = data.begin() + static_cast<std::ptrdiff_t>(sizeof(header) + header.path_size);
    request.menu_arguments.assign(menu, menu + header.menu_size);
    request.disc.assign(menu + header.menu_size, menu + header.menu_size + header.disc_size);
    request.arguments.assign(menu + header.menu_size + header.disc_size, data.end());
    return request;
}

fs::path own_program([[maybe_unused]] const char* name) {
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
#else
    std::error_code error;
    const fs::path path = fs::read_symlink("/proc/self/exe", error);
    return error ? fs::absolute(name) : path;
#endif
}

fs::path from_utf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

/// Runs a program with the arguments of this one, `more` and a request, and returns its exit status.
int run_process(const fs::path& program, [[maybe_unused]] int argc, [[maybe_unused]] char** argv,
                const std::vector<std::string>& more, const std::string& request_file) {
    std::fflush(nullptr);
#ifdef _WIN32
    std::wstring command = GetCommandLineW();
    for (const std::string& argument : more) command += L" \"" + from_utf8(argument).wstring() + L"\"";
    command += L" " + fs::path(kStartOption).wstring() + L" \"" + fs::path(request_file).wstring() + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup,
                        &process)) {
        return -1;
    }
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD status = 1;
    GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    return static_cast<int>(status);
#else
    std::vector<std::string> words(argv, argv + argc);
    words.insert(words.end(), more.begin(), more.end());
    words.insert(words.end(), {kStartOption, request_file});
    std::vector<char*> pointers;
    for (std::string& word : words) pointers.push_back(word.data());
    pointers.push_back(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        execv(program.c_str(), pointers.data());
        _exit(127);
    }
    int status = 0;
    if (child < 0 || waitpid(child, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

} // namespace

std::string recompiled_program_name(uint64_t checksum) {
    char name[32];
    std::snprintf(name, sizeof(name), "programs/%016llX", static_cast<unsigned long long>(checksum));
#ifdef _WIN32
    return std::string(name) + ".exe";
#else
    return name;
#endif
}

std::vector<std::string> read_disc_game(const std::string& file) {
    std::vector<std::string> lines;
    std::ifstream in(file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // A quote or a backslash at the end would change how Windows takes the arguments apart. No path has those.
        if (line.find('"') != std::string::npos || line.ends_with('\\')) return {};
        lines.push_back(std::move(line));
    }
    return lines;
}

int run_programs(int argc, char** argv, int (*run)(int argc, char** argv)) {
    std::vector<std::string> disc_game;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], kDiscGameOption) == 0) disc_game = read_disc_game(argv[i + 1]);
        // Another process waits for this one and starts what comes next.
        if (std::strcmp(argv[i], kStartOption) == 0) {
            g_request_file = argv[i + 1];
            const int status = run(argc, argv);
            // The menu comes back after a program that it has started, unless the window was closed.
            if (g_request && g_request->menu_checksum != 0 && !g_next && !display_window_closed()) {
                write_request(g_request_file, {g_request->menu_checksum, kMenu, g_request->menu_arguments, 0, {}});
            }
            return status;
        }
    }
    std::error_code error;
    const auto number = std::chrono::system_clock::now().time_since_epoch().count();
    const fs::path file = fs::temp_directory_path(error) / ("anypsp_start_" + std::to_string(number));
    g_request_file = file.string();
    int status = run(argc, argv);
    while (fs::exists(file, error)) {
        const auto request = read_request(g_request_file);
        const bool from_disc = request && !disc_game.empty() && request->path.starts_with("disc0:");
        const fs::path own = from_disc ? from_utf8(disc_game[0]) : own_program(argv[0]);
        const std::vector<std::string> more(disc_game.begin() + (from_disc ? 1 : 0), from_disc ? disc_game.end() : disc_game.begin());
        fs::path program = own;
        if (request) {
            const fs::path recompiled = own.parent_path() / recompiled_program_name(request->checksum);
            if (fs::is_regular_file(recompiled, error)) program = recompiled;
        }
        status = run_process(program, argc, argv, more, g_request_file);
        if (const auto after = read_request(g_request_file); status == -1 || (after && request && status != 0)) {
            std::fprintf(stderr, "[AnyPSP] The next program did not start\n");
            break;
        }
    }
    fs::remove(file, error);
    return status;
}

void take_start_request(const char* file) {
    g_request = read_request(file);
    std::error_code error;
    fs::remove(file, error); // what is there when this program has ended is its own request
    if (!g_request) throw std::runtime_error("Cannot read which program to start");
    if (!g_request->disc.empty() && g_request->disc != vfs_disc_image()) set_disc_image(g_request->disc);
}

const std::optional<StartRequest>& start_request() { return g_request; }
const std::optional<StartRequest>& next_program() { return g_next; }

bool start_request_is_for_other(uint64_t own_checksum) { return g_request && g_request->checksum != own_checksum; }

void write_start_arguments(CpuContext* ctx, const char* own_path) {
    std::vector<uint8_t> arguments;
    if (own_path) arguments.assign(own_path, own_path + std::strlen(own_path) + 1u);
    if (g_request) arguments = g_request->arguments;
    const auto size = static_cast<uint32_t>(arguments.size());
    const uint32_t room = std::max(0xC0u, (size + 63u) & ~63u), address = sysmem::user_end(ctx->mem) - room;
    if (size != 0) ctx->mem->write_block(address, arguments.data(), size);
    ctx->r[4] = size;
    ctx->r[5] = size != 0 ? address : 0u;
    ctx->r[29] = address - 0x40u;
}

int32_t run_requested_program(CpuContext* ctx) {
    loader::ProgramFile opened;
    if (!g_request || read_program(g_request->path, opened) != 0) throw std::runtime_error("The program is gone");
    std::fprintf(stderr,
                 "[AnyPSP] %s runs in the interpreter, which is slow. Recompile it and put it here to make it fast: %s\n",
                 g_request->path.c_str(), recompiled_program_name(g_request->checksum).c_str());
    if (opened.large_memory) ctx->mem->use_large_memory();
    write_start_arguments(ctx, "");
    auto elf = loader::load_elf_from_memory(opened.executable);
    if (!elf.segments.empty() && elf.segments[0].vaddr < 0x08000000u) elf.rebase(kProgramBase);
    ProgramInfo program;
    program.name = elf.module_info.name;
    program.attributes = elf.module_info.attributes;
    program.version = elf.module_info.version;
    program.gp = elf.module_info.gp_value;
    program.image_end = elf.end_address();
    const auto sizes = elf.memory_sizes();
    program.text_size = sizes.text;
    program.data_size = sizes.data;
    program.bss_size = sizes.bss;
    program.start_priority = elf.start_thread().priority;
    program.start_stack = elf.start_thread().stack_size;
    for (const auto& segment : elf.segments) {
        program.segments.emplace_back(segment.vaddr, segment.memsz);
        ctx->mem->write_block(segment.vaddr, segment.data.data(), segment.data.size());
    }
    for (const auto& import : elf.imports) {
        if (import.is_variable) program.variables.push_back({import.library, import.nid, 0u, import.uses});
        else program.imports.push_back({import.library, import.nid, import.stub_addr});
    }
    for (const auto& entry : elf.exports) {
        if (entry.is_variable) program.offered_variables.push_back({entry.library, entry.nid, entry.target_addr});
        if (entry.library == "root" || entry.is_variable || !ctx->dispatch_table) continue;
        ctx->dispatch_table->register_export(entry.library, entry.nid, entry.target_addr);
    }
    ctx->r[28] = program.gp;
    ctx->pc = elf.entry_point;
    return run_guest_main(ctx, elf.entry_point, program);
}

namespace {

/// The checksum of a program file. Sets $v0 and returns 0 when it cannot be started.
uint64_t program_checksum(CpuContext* ctx, const std::string& path) {
    try {
        loader::ProgramFile program;
        if (const uint32_t error = read_program(path, program)) {
            ctx->r[2] = error;
            return 0;
        }
        if (loader::load_elf_from_memory(program.executable).segments.empty()) throw std::runtime_error("no segments");
        return code_checksum(program.executable);
    } catch (const std::runtime_error& error) {
        std::fprintf(stderr, "[AnyPSP] Cannot start %s: %s\n", path.c_str(), error.what());
        ctx->r[2] = kErrUnsupportedType;
        return 0;
    }
}

/// Reads arguments: their size and address. Returns false after setting $v0.
bool read_arguments(CpuContext* ctx, uint32_t at, std::vector<uint8_t>& out) {
    const uint32_t size = ctx->mem->read_u32(at), address = ctx->mem->read_u32(at + 4u);
    if (size > kMostArguments || (size != 0 && (address == 0 || (address & 0x80000000u) != 0u))) {
        ctx->r[2] = kErrIllegalAddress;
        return false;
    }
    out.resize(size);
    if (size != 0) ctx->mem->read_block(address, out.data(), size);
    return true;
}

/// Ends this program for the other one. Does not return while a program runs.
void start_next(CpuContext* ctx, StartRequest request) {
    if (!g_request_file.empty() && !write_request(g_request_file, request)) {
        throw std::runtime_error("Cannot write down which program to start");
    }
    g_next = std::move(request);
    ctx->halted = true;
    ctx->r[2] = 0;
    guest_end_program();
}

// SceKernelLoadExecVSHParam, as uOFW's loadexec_kernel.h documents it: size, args, argp, key, vshmainArgs, vshmainArgp...
constexpr uint32_t kArguments = 4u, kMenuArguments = 16u;

/// Reads what the menu leaves for its next start. The menu only believes notes of 0x20 or 0x400 bytes
/// that begin with their size and 0x20, and does not write these itself: the start does.
bool read_menu_arguments(CpuContext* ctx, uint32_t params, std::vector<uint8_t>& out) {
    if (!read_arguments(ctx, params + kMenuArguments, out)) return false;
    const uint32_t start[2] = {static_cast<uint32_t>(out.size()), 0x20u};
    if (out.size() >= sizeof(start)) std::memcpy(out.data(), start, sizeof(start));
    return true;
}

// sceKernelExitVSHVSH(SceKernelLoadExecVSHParam*): the menu starts anew.
void sceKernelExitVSHVSH(CpuContext* ctx) {
    const uint32_t params = ctx->r[4];
    StartRequest request;
    request.path = kMenu;
    if (params != 0 && !read_menu_arguments(ctx, params, request.arguments)) return;
    request.checksum = program_checksum(ctx, request.path);
    if (request.checksum != 0) start_next(ctx, std::move(request));
}

// sceKernelLoadExecVSHMs2(file, SceKernelLoadExecVSHParam*) and the others for discs and memory sticks
void load_exec_from_menu(CpuContext* ctx) {
    const uint32_t path = ctx->r[4], params = ctx->r[5];
    if (path == 0 || params == 0) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    StartRequest request;
    request.path = vfs_full_path(ctx->mem->read_cstr(path));
    if (!read_arguments(ctx, params + kArguments, request.arguments)) return;
    if (!read_menu_arguments(ctx, params, request.menu_arguments)) return;
    request.menu_checksum = program_checksum(ctx, kMenu);
    request.checksum = program_checksum(ctx, request.path);
    if (request.checksum != 0) start_next(ctx, std::move(request));
}

/// The ones for development hardware.
void only_for_developers(CpuContext* ctx) { ctx->r[2] = 0x80020002u; }

} // namespace

// sceKernelLoadExec(file, params). Does not return when it works.
void sceKernelLoadExec(CpuContext* ctx) {
    const uint32_t path = ctx->r[4], params = ctx->r[5];
    if (guest_in_interrupt()) {
        ctx->r[2] = kErrIllegalContext;
        return;
    }
    if (path == 0 || ((path | params) & 0x80000000u) != 0u) {
        ctx->r[2] = kErrIllegalAddress;
        return;
    }
    StartRequest request;
    request.path = ctx->mem->read_cstr(path);
    if (g_request) {
        request.menu_checksum = g_request->menu_checksum;
        request.menu_arguments = g_request->menu_arguments;
    }
    request.checksum = program_checksum(ctx, request.path);
    if (request.checksum == 0) return;
    // SceKernelLoadExecParam: size, args, argp, key. Without it the program gets its own path.
    if (params != 0) {
        if (!read_arguments(ctx, params + kArguments, request.arguments)) return;
    } else {
        request.arguments.assign(request.path.c_str(), request.path.c_str() + request.path.size() + 1u);
    }
    request.path = vfs_full_path(request.path);
    start_next(ctx, std::move(request));
}

// The numbers of these functions in different versions of the firmware: see sceFirmwareNids.
void register_menu_starts(nid::NidRegistry& reg) {
    // sceKernelLoadExecNpDrm(file, SceKernelLoadExecParam*) starts programs from the PlayStation Store. uOFW (loadexec.c) and
    // JPCSP do what sceKernelLoadExec does, after asking for the key. One that is still encrypted gives an error here.
    for (const uint32_t nid : {0xAA5FC85Bu, 0x8ADA38D3u}) {
        reg.register_handler("LoadExecForUser", nid, "sceKernelLoadExecNpDrm", &sceKernelLoadExec, true);
    }
    // uOFW: sceKernelExitGame is this one with 0. What the kernel's restart does with another argument is not known.
    reg.register_handler("LoadExecForUser", 0xD1FB50DCu, "LoadExecForUser_D1FB50DC",
                         reg.lookup("LoadExecForUser", 0x05572A5Fu)->handler, true);
    reg.register_variants("LoadExecForKernel", "sceKernelExitVSHVSH", &sceKernelExitVSHVSH,
                          {0xA3D5E142u, 0x08F7166Cu, 0x5154628Du, 0x5AA1A6D2u, 0x94A1C627u,
                           0xAEFEF0F4u, 0xD1E9A3D9u});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHDisc", &load_exec_from_menu,
                          {0x1B97BDB3u, 0x067753D8u, 0x3C750E80u, 0x45C6125Bu, 0x73BAD4F8u,
                           0x8985FE04u, 0xD8320A28u});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHMs1", &load_exec_from_menu,
                          {0x31DF42BFu, 0x4FB44D27u, 0x7286CF0Bu, 0x783EA19Fu, 0x7C97AFDBu,
                           0xF2BFD4ACu, 0xF2F73F8Fu});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHMs2", &load_exec_from_menu,
                          {0x28D0D249u, 0x18910264u, 0x254F01CBu, 0x3D805DE6u, 0x6409EEE5u,
                           0x88F9B473u, 0xD940C83Cu});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHMs3", &load_exec_from_menu,
                          {0x70901231u, 0x2B073A4Fu, 0x2EBBA360u, 0x4B666644u, 0xBAEB4B89u,
                           0xCC6A47D2u, 0xE09DAFDCu});
    // uOFW (loadexec.c): these differ only in the kind of program that the kernel notes down.
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHMs4", &load_exec_from_menu,
                          {0x061D9514u, 0x16A68007u, 0x2337C49Fu, 0x41D9398Eu, 0x5012BB18u, 0x8E9199D2u, 0xCEFE1100u});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHMs5", &load_exec_from_menu,
                          {0xB7AB08DAu, 0x032A7938u, 0x4F2C345Fu, 0x6FF69DB0u, 0x88F03BAFu, 0xAE7CB8A1u, 0xD35D6403u});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHDiscUpdater", &load_exec_from_menu,
                          {0x821BE114u, 0x179D905Au, 0x1D92805Bu, 0x6504FDC9u, 0xA882234Du, 0xD364D324u, 0xD4B49C4Bu});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecVSHDiscDebug", &only_for_developers,
                          {0x7B7C47EFu, 0x00FC0987u, 0x0EC5CEFBu, 0x1B305B09u, 0x68053E60u, 0xCFF2CA41u, 0xDEA6A7FCu});
    reg.register_variants("LoadExecForKernel", "sceKernelLoadExecBufferVSHUsbWlanDebug", &only_for_developers,
                          {0x4F41E75Eu, 0x0873F9D8u, 0x0C12D5DCu, 0x2B8813AFu, 0x78C4D931u, 0x905FDDB6u, 0xA4D40648u});
    reg.register_variants("LoadExecForKernel", "sceKernelCheckExitCallback", &tm_check_exit_callback,
                          {0x659188E1u, 0x2E96EDF8u, 0x6EAB5462u, 0xB57D0DECu, 0xB848CC2Cu, 0xBBB283C8u, 0xEF9C9627u});
    reg.register_variants("LoadExecForKernel", "sceKernelInvokeExitCallback", &tm_invoke_exit_callback,
                          {0x62A27008u, 0x1F08547Au, 0x63BB2F2Cu, 0x8CE2AB86u, 0x915A8B44u, 0xDB53926Cu, 0xE6ED850Eu});
    reg.register_variants("LoadExecForKernel", "sceKernelUnregisterExitCallback", &tm_unregister_exit_callback,
                          {0xD9739B89u, 0x2124A18Du, 0x24114598u, 0x3B5508E9u, 0x71EF3793u, 0x71F9FB1Bu, 0x7C0ADE1Fu});
}

} // namespace anypsp::prx

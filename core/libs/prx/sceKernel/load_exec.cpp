#include "libs/prx/sceKernel/load_exec.hpp"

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

std::string g_request_file; // where the next request goes, for the process that waits
std::optional<StartRequest> g_request, g_next;

bool write_request(const std::string& file, const StartRequest& request) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    const auto path_size = static_cast<uint32_t>(request.path.size());
    out.write(reinterpret_cast<const char*>(&request.checksum), sizeof(request.checksum));
    out.write(reinterpret_cast<const char*>(&path_size), sizeof(path_size));
    out.write(request.path.data(), path_size);
    out.write(reinterpret_cast<const char*>(request.arguments.data()),
              static_cast<std::streamsize>(request.arguments.size()));
    out.close();
    return !out.fail();
}

std::optional<StartRequest> read_request(const std::string& file) {
    std::ifstream in(file, std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    StartRequest request;
    uint32_t path_size = 0;
    constexpr size_t kHeader = sizeof(request.checksum) + sizeof(path_size);
    if (data.size() < kHeader) return std::nullopt;
    std::memcpy(&request.checksum, data.data(), sizeof(request.checksum));
    std::memcpy(&path_size, data.data() + sizeof(request.checksum), sizeof(path_size));
    if (path_size > data.size() - kHeader) return std::nullopt;
    request.path = data.substr(kHeader, path_size);
    request.arguments.assign(data.begin() + static_cast<std::ptrdiff_t>(kHeader + path_size), data.end());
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

/// Runs a program with the arguments of this one and a request, and returns its exit status.
int run_process(const fs::path& program, [[maybe_unused]] int argc, [[maybe_unused]] char** argv,
                const std::string& request_file) {
    std::fflush(nullptr);
#ifdef _WIN32
    std::wstring command = GetCommandLineW();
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

int run_programs(int argc, char** argv, int (*run)(int argc, char** argv)) {
    for (int i = 1; i + 1 < argc; ++i) {
        // Another process waits for this one and starts what comes next.
        if (std::strcmp(argv[i], kStartOption) == 0) {
            g_request_file = argv[i + 1];
            return run(argc, argv);
        }
    }
    std::error_code error;
    const auto number = std::chrono::system_clock::now().time_since_epoch().count();
    const fs::path file = fs::temp_directory_path(error) / ("anypsp_start_" + std::to_string(number));
    g_request_file = file.string();
    int status = run(argc, argv);
    while (fs::exists(file, error)) {
        const auto request = read_request(g_request_file);
        const fs::path own = own_program(argv[0]);
        fs::path program = own;
        if (request) {
            const fs::path recompiled = own.parent_path() / recompiled_program_name(request->checksum);
            if (fs::is_regular_file(recompiled, error)) program = recompiled;
        }
        status = run_process(program, argc, argv, g_request_file);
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
    start_in_folder_of(g_request->path);
}

const std::optional<StartRequest>& start_request() { return g_request; }
const std::optional<StartRequest>& next_program() { return g_next; }

bool start_request_is_for_other(uint64_t own_checksum) { return g_request && g_request->checksum != own_checksum; }

void write_start_arguments(CpuContext* ctx, const char* own_path) {
    std::vector<uint8_t> arguments(own_path, own_path + std::strlen(own_path) + 1u);
    if (g_request) arguments = g_request->arguments;
    const auto size = static_cast<uint32_t>(arguments.size());
    const uint32_t room = std::max(0xC0u, (size + 63u) & ~63u), address = sysmem::user_end(ctx->mem) - room;
    if (size != 0) ctx->mem->write_block(address, arguments.data(), size);
    ctx->r[4] = size;
    ctx->r[5] = size != 0 ? address : 0u;
    ctx->r[29] = address - 0x40u;
}

int32_t run_requested_program(CpuContext* ctx) {
    std::vector<uint8_t> file;
    if (!g_request || vfs_read_file(g_request->path, file) != 0) throw std::runtime_error("The program is gone");
    std::fprintf(stderr,
                 "[AnyPSP] %s runs in the interpreter, which is slow. Recompile it and put it here to make it fast: %s\n",
                 g_request->path.c_str(), recompiled_program_name(g_request->checksum).c_str());
    const auto opened = loader::open_program(file);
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
        if (!import.is_variable) program.imports.push_back({import.library, import.nid, import.stub_addr});
    }
    for (const auto& entry : elf.exports) {
        if (entry.library == "root" || entry.is_variable || !ctx->dispatch_table) continue;
        ctx->dispatch_table->register_export(entry.library, entry.nid, entry.target_addr);
    }
    ctx->r[28] = program.gp;
    ctx->pc = elf.entry_point;
    return run_guest_main(ctx, elf.entry_point, program);
}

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
    std::vector<uint8_t> file;
    if (const uint32_t error = vfs_read_file(request.path, file)) {
        ctx->r[2] = error;
        return;
    }
    try {
        const auto program = loader::open_program(file);
        if (loader::load_elf_from_memory(program.executable).segments.empty()) throw std::runtime_error("no segments");
        request.checksum = code_checksum(program.executable);
    } catch (const std::runtime_error& error) {
        std::fprintf(stderr, "[AnyPSP] Cannot start %s: %s\n", request.path.c_str(), error.what());
        ctx->r[2] = kErrUnsupportedType;
        return;
    }
    // SceKernelLoadExecParam: size, args, argp, key. Without it the program gets its own path.
    if (params != 0) {
        const uint32_t size = ctx->mem->read_u32(params + 4u), address = ctx->mem->read_u32(params + 8u);
        if (size > kMostArguments || (size != 0 && (address == 0 || (address & 0x80000000u) != 0u))) {
            ctx->r[2] = kErrIllegalAddress;
            return;
        }
        request.arguments.resize(size);
        if (size != 0) ctx->mem->read_block(address, request.arguments.data(), size);
    } else {
        request.arguments.assign(request.path.c_str(), request.path.c_str() + request.path.size() + 1u);
    }
    request.path = vfs_full_path(request.path);
    if (!g_request_file.empty() && !write_request(g_request_file, request)) {
        throw std::runtime_error("Cannot write down which program to start");
    }
    g_next = std::move(request);
    ctx->halted = true;
    ctx->r[2] = 0;
    guest_end_program();
}

} // namespace anypsp::prx

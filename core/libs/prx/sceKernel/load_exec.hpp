#pragma once

#include "runtime/cpu_context.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace anypsp::nid {
class NidRegistry;
}

namespace anypsp::prx {

// A program can start another one in its place (sceKernelLoadExec). The other one gets a process of
// its own, so that nothing is left of the first: the program that the user started stays behind
// without a window, starts one program after the other and waits for each to end. It prefers a
// recompiled version, `programs/<checksum>` next to itself. Without one the interpreter runs the file.

/// What the next program is.
struct StartRequest {
    uint64_t checksum = 0;          ///< code_checksum() of its ELF file
    std::string path;               ///< its file on the PSP
    std::vector<uint8_t> arguments; ///< for its module_start
    uint64_t menu_checksum = 0;     ///< when the PSP's menu starts it: the menu, which comes back afterwards
    std::vector<uint8_t> menu_arguments;
    uint32_t vblanks = 0; ///< how many the programs before it have seen
    std::string disc{};   ///< the image in the drive, which may be another one than at the start
};

/// Runs `run`, which is all of a recompiled program, and then the programs that it starts.
int run_programs(int argc, char** argv, int (*run)(int argc, char** argv));

/// The option for the program that belongs to the disc, when another one such as the PSP's menu can start it. It is followed by
/// a file (UTF-8) with a line for the program and one for each of its arguments, which count more than those of the other one.
constexpr const char* kDiscGameOption = "--disc-game";

/// What such a file says: the program first. Empty when it cannot be read.
std::vector<std::string> read_disc_game(const std::string& file);

/// The option with which run_programs() starts a program, followed by a file with the request.
constexpr const char* kStartOption = "--start-request";

/// Reads that file. The program starts in the folder of its own file. Throws std::runtime_error.
void take_start_request(const char* file);
const std::optional<StartRequest>& start_request();

/// Puts the arguments of the program at the end of the memory: those of the request, or else
/// `own_path`, which can be null. Sets the registers for them and the stack pointer below.
void write_start_arguments(CpuContext* ctx, const char* own_path);

/// Whether another program than the recompiled one was requested.
bool start_request_is_for_other(uint64_t own_checksum);

/// Loads the requested program from its file and runs it in the interpreter. Like run_guest_main().
int32_t run_requested_program(CpuContext* ctx);

/// The program that the last sceKernelLoadExec named, once this one has ended.
const std::optional<StartRequest>& next_program();

/// `programs/<checksum>` next to the running program, with the ending of programs on this system.
std::string recompiled_program_name(uint64_t checksum);

void sceKernelLoadExec(CpuContext* ctx);

/// Starting programs from the PSP's menu, and the menu itself again. After sceFirmwareNids.
void register_menu_starts(nid::NidRegistry& reg);

} // namespace anypsp::prx

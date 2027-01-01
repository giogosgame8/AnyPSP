#include "launcher/build_job.hpp"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace anypsp::launcher {

namespace fs = std::filesystem;

namespace {

/// What anypsp-recomp said when it gave up, or nothing.
std::string recompiler_error(const fs::path& output) {
    static const std::string kStart = "[anypsp-recomp error] ";
    std::ifstream in(output);
    for (std::string line; std::getline(in, line);) {
        if (line.starts_with(kStart)) return line.substr(kStart.size());
    }
    return {};
}

} // namespace

fs::path find_program(const fs::path& name) {
    std::error_code ignored;
    if (name.has_parent_path()) return fs::is_regular_file(name, ignored) ? name : fs::path();
    wchar_t found[1024];
    const DWORD length = SearchPathW(nullptr, name.c_str(), L".exe", 1024, found, nullptr);
    if (length > 0 && length < 1024) return found;
    if (name != "cmake") return {};
    for (const wchar_t* place : {L"%ProgramFiles%\\CMake\\bin\\cmake.exe",
                                 L"%ProgramFiles%\\Microsoft Visual Studio\\2022\\Community\\Common7\\IDE\\CommonExtensions\\Microsoft\\CMake\\CMake\\bin\\cmake.exe",
                                 L"%ProgramFiles(x86)%\\Microsoft Visual Studio\\2022\\BuildTools\\Common7\\IDE\\CommonExtensions\\Microsoft\\CMake\\CMake\\bin\\cmake.exe"}) {
        if (ExpandEnvironmentStringsW(place, found, 1024) != 0 && fs::is_regular_file(found, ignored)) return found;
    }
    return {};
}

void* start_program(const fs::path& program, const std::vector<std::wstring>& arguments, const fs::path& folder,
                    const fs::path& output, bool in_background) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const HANDLE file = CreateFileW(output.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = startup.hStdError = file;
    PROCESS_INFORMATION process{};
    std::wstring line = command_line(program, arguments);
    const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | (in_background ? BELOW_NORMAL_PRIORITY_CLASS : 0u);
    const BOOL started = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE, flags, nullptr,
                                        folder.c_str(), &startup, &process);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (!started) return nullptr;
    if (in_background) {
        // A build and everything it starts ends with the launcher.
        static const HANDLE job = [] {
            const HANDLE created = CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
            return created;
        }();
        AssignProcessToJobObject(job, process.hProcess);
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    return process.hProcess;
}

size_t compilers_at_once() {
    constexpr uint64_t kMemoryOfOne = 1000u << 20;
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    const uint64_t fit = GlobalMemoryStatusEx(&memory) ? memory.ullAvailPhys / kMemoryOfOne : 1u;
    const uint64_t most = std::min<uint64_t>(MAXIMUM_WAIT_OBJECTS, std::thread::hardware_concurrency() / 2u);
    return static_cast<size_t>(std::max<uint64_t>(1u, std::min(fit, most)));
}

void BuildJob::start(const Game& game, const fs::path& recompiler, const fs::path& source, const fs::path& compiler,
                     void (*finished)(void*), void* context) {
    if (running_) return;
    if (thread_.joinable()) thread_.join();
    running_ = true;
    cancelled_ = false;
    file_ = game.file;
    {
        const std::lock_guard lock(mutex_);
        error_.clear();
        step_.clear();
    }
    thread_ = std::thread([this, game, steps = build_steps(game, recompiler, source), compiler, finished, context] {
        try {
            run(game, steps, compiler);
        } catch (const std::exception& problem) {
            const std::lock_guard lock(mutex_);
            error_ = problem.what();
        }
        running_ = false;
        finished(context);
    });
}

void BuildJob::cancel() {
    cancelled_ = true;
    if (thread_.joinable()) thread_.join();
}

void BuildJob::show(const std::string& step) {
    const std::lock_guard lock(mutex_);
    step_ = step;
}

/// Ends when all are done, or with an exception after the first that fails.
void BuildJob::run_together(const Game& game, const std::vector<BuildStep>& steps, size_t at_once) {
    struct Running {
        HANDLE process;
        const BuildStep* step;
    };
    std::vector<Running> running;
    size_t next = 0;
    std::string problem;
    while (!running.empty() || next < steps.size()) {
        while (problem.empty() && !cancelled_ && next < steps.size() && running.size() < at_once) {
            const BuildStep& step = steps[next++];
            const fs::path program = find_program(step.program);
            const fs::path output = step.output.empty() ? game.folder() / "build.txt" : step.output;
            const HANDLE process = program.empty() ? nullptr : start_program(program, step.arguments, game.folder(), output, true);
            if (process) running.push_back({process, &step});
            else problem = step.program.filename().string() + (program.empty() ? " is missing. It is needed to build games." : " cannot be started.");
        }
        if (running.empty()) break;
        if (steps.size() > 1) show(steps.front().what + ", " + std::to_string((next - running.size()) * 100u / steps.size()) + " %");
        std::vector<HANDLE> processes;
        for (const auto& one : running) processes.push_back(one.process);
        WaitForMultipleObjects(static_cast<DWORD>(processes.size()), processes.data(), FALSE, 100);
        for (size_t i = running.size(); i-- > 0;) {
            const auto [process, step] = running[i];
            if (cancelled_ || !problem.empty()) TerminateProcess(process, 1); // what it started ends with the launcher
            if (WaitForSingleObject(process, 0) != WAIT_OBJECT_0) continue;
            DWORD code = 1;
            GetExitCodeProcess(process, &code);
            CloseHandle(process);
            running.erase(running.begin() + static_cast<std::ptrdiff_t>(i));
            if (code == 0 || cancelled_ || !problem.empty()) continue;
            const fs::path all = game.folder() / "build.txt";
            if (!step->output.empty()) fs::copy_file(step->output, all, fs::copy_options::overwrite_existing);
            problem = recompiler_error(all);
            if (problem.empty()) problem = step->what + " did not work. The reason is in build.txt in the game's folder.";
        }
    }
    if (!problem.empty() && !cancelled_) throw std::runtime_error(problem);
}

void BuildJob::run(const Game& game, const std::vector<BuildStep>& steps, const fs::path& compiler) {
    fs::create_directories(game.folder());
    forget_moved_build(game);
    if (!game.has_disc()) {
        show("Copying the game's files");
        copy_files(game);
    }
    for (const auto& step : steps) {
        show(step.what);
        run_together(game, {step}, 1);
        if (cancelled_) return;
        if (compiler.empty()) continue;
        const CompilerSteps rest = compiler_steps(game, compiler); // the other steps are for CMake
        run_together(game, rest.files, compilers_at_once());
        if (cancelled_) return;
        show(rest.link.what);
        run_together(game, {rest.link}, 1);
        if (cancelled_) return;
        break;
    }
    fs::copy_file(build_result(game), game.program, fs::copy_options::overwrite_existing);
}

std::string BuildJob::step() const {
    const std::lock_guard lock(mutex_);
    return step_;
}

std::string BuildJob::error() const {
    const std::lock_guard lock(mutex_);
    return error_;
}

} // namespace anypsp::launcher

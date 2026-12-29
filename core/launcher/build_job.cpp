#include "launcher/build_job.hpp"

#include <windows.h>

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

void BuildJob::start(const Game& game, const fs::path& recompiler, const fs::path& source, void (*finished)(void*),
                     void* context) {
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
    thread_ = std::thread([this, game, steps = build_steps(game, recompiler, source), finished, context] {
        try {
            run(game, steps);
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

void BuildJob::run(const Game& game, const std::vector<BuildStep>& steps) {
    fs::create_directories(game.folder());
    forget_moved_build(game);
    if (!game.has_disc()) {
        {
            const std::lock_guard lock(mutex_);
            step_ = "Copying the game's files";
        }
        copy_files(game);
    }
    for (const auto& step : steps) {
        {
            const std::lock_guard lock(mutex_);
            step_ = step.what;
        }
        const fs::path program = find_program(step.program);
        if (program.empty()) throw std::runtime_error(step.program.filename().string() + " is missing. It is needed to build games.");
        const HANDLE process = start_program(program, step.arguments, game.folder(), game.folder() / "build.txt", true);
        if (!process) throw std::runtime_error(step.program.filename().string() + " cannot be started.");
        while (WaitForSingleObject(process, 100) == WAIT_TIMEOUT) {
            if (cancelled_) TerminateProcess(process, 1); // what it started ends with the launcher
        }
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        if (cancelled_) return;
        if (code != 0) {
            const std::string reason = recompiler_error(game.folder() / "build.txt");
            throw std::runtime_error(!reason.empty() ? reason : step.what + " did not work. The reason is in build.txt in the game's folder.");
        }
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

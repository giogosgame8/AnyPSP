#pragma once

#include "launcher/library.hpp"

#include <atomic>
#include <mutex>
#include <thread>

namespace anypsp::launcher {

/// Finds a program in the PATH, or CMake where its installer and Visual Studio put it. Empty when it is not there.
std::filesystem::path find_program(const std::filesystem::path& name);

/// Starts a program without a console; its output goes to a file. Returns the process, or null.
void* start_program(const std::filesystem::path& program, const std::vector<std::wstring>& arguments,
                    const std::filesystem::path& folder, const std::filesystem::path& output, bool in_background);

/// How many files are compiled at the same time: half of what the processor can do, and no more than fit into the memory.
size_t compilers_at_once();

/// Builds a game while the window goes on. The computer stays usable: the build runs with low priority.
class BuildJob {
public:
    ~BuildJob() { cancel(); }

    /// Starts to build. `finished` is called from another thread.
    void start(const Game& game, const std::filesystem::path& recompiler, const std::filesystem::path& source,
               const std::filesystem::path& compiler, void (*finished)(void*), void* context);
    void cancel();

    bool running() const { return running_; }
    std::string step() const;  ///< what it does now
    std::string error() const; ///< why the last build failed, or empty
    std::filesystem::path file() const { return file_; }

private:
    void run(const Game& game, const std::vector<BuildStep>& steps, const std::filesystem::path& compiler);
    void run_together(const Game& game, const std::vector<BuildStep>& steps, size_t at_once);
    void show(const std::string& step);

    std::thread thread_;
    std::atomic<bool> running_{false}, cancelled_{false};
    mutable std::mutex mutex_;
    std::string step_, error_;
    std::filesystem::path file_;
};

} // namespace anypsp::launcher

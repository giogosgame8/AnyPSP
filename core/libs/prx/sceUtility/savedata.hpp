#pragma once

#include "libs/prx/sceUtility/dialog_screen.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace anypsp {
struct CpuContext;
}

namespace anypsp::prx {

/// What a dialog does when there is no user to answer it.
enum class Unattended { Wait, Confirm, ConfirmDeletes };

/// One use of the save data dialog: reads or writes `ms0:/PSP/SAVEDATA`, after a question to the
/// user in the modes that have one.
///
/// A PSP encrypts protected files with its own keys, which AnyPSP does not have. Protected files
/// are stored as they are and only carry a checksum, so saves cannot be exchanged with a PSP.
class SavedataDialog {
public:
    /// `param` is the program's SceUtilitySavedataParam. Without a user, `unattended`
    /// answers after a while; `Confirm` still cancels when the question is about deleting.
    SavedataDialog(CpuContext* ctx, uint32_t param, Unattended unattended);

    /// True for the modes that show something.
    bool visible() const;

    /// Goes one step on. Returns the result once the dialog is over.
    std::optional<uint32_t> update(CpuContext* ctx, uint32_t pressed);

private:
    struct Slot {
        std::string save;
        bool exists = false;
        std::string label, modified; ///< the time, in an order that can be compared
        SaveEntry entry;
    };
    enum class Stage { Start, List, Question, Working, Message };

    uint32_t run(CpuContext* ctx);
    void find_slots(CpuContext* ctx);
    bool ask_list(CpuContext* ctx);
    void ask(const std::string& question, size_t words);
    /// Gives the screen what the PSP's own look needs. `words` is the number of the message in its file.
    void show(SaveScreen::Part part, size_t words);
    void show_list(size_t selected);
    void describe(CpuContext* ctx, Slot& slot);
    std::optional<uint32_t> work(CpuContext* ctx);
    std::optional<uint32_t> refused();
    std::optional<uint32_t> confirmed(CpuContext* ctx);
    std::optional<uint32_t> begin(CpuContext* ctx);
    void tell(CpuContext* ctx, uint32_t result);
    std::optional<uint32_t> told(CpuContext* ctx);

    uint32_t param_;
    uint32_t mode_ = 0;
    bool cross_confirms_ = true;
    Unattended unattended_;
    uint32_t updates_ = 0, working_ = 0;
    Stage stage_ = Stage::Start;
    DialogScreen screen_;
    std::vector<Slot> slots_;
    size_t chosen_ = 0;
    uint32_t result_ = 0; // what the message on screen is about
};

/// One use of the dialog that installs a game's data: copies the files of `disc0:/PSP_GAME/INSDIR` to a folder of its own
/// among the saves and describes it in PARAM.SFO. What is copied, where to and the file's entries are as in PPSSPP, the
/// fields of the parameters as in JPCSP.
class DataInstall {
public:
    static constexpr const char* kFolder = "disc0:/PSP_GAME/INSDIR";
    struct File {
        std::string name;
        uint64_t size = 0;
    };

    /// `param` is the program's SceUtilityGamedataInstallParams.
    DataInstall(uint32_t param, std::vector<File> files);
    bool empty() const { return total_ == 0; }

    /// Copies the next part. Returns the result once everything is over.
    std::optional<uint32_t> update(CpuContext* ctx);
    uint32_t percent() const { return total_ != 0 ? static_cast<uint32_t>(copied_ * 100u / total_) : 100u; }

private:
    void start(CpuContext* ctx);
    void copy_part();
    void finish(CpuContext* ctx);

    uint32_t param_;
    std::vector<File> files_;
    uint64_t total_ = 0, copied_ = 0;
    size_t file_ = 0;              ///< the one that is copied now
    std::filesystem::path folder_; ///< on the memory stick, empty before the start
    std::vector<uint8_t> data_;    ///< of this file
    size_t written_ = 0;
    std::ofstream out_;
};

/// Saves the picture that a program describes in its SceUtilityScreenshotParams as a PNG file in `ms0:/PSP/SCREENSHOT`,
/// with the name JPCSP gives it. False when that is not possible, also for JPEG, which AnyPSP cannot write.
bool save_screenshot(CpuContext* ctx, uint32_t param);

} // namespace anypsp::prx

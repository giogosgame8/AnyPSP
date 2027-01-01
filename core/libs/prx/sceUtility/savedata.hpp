#pragma once

#include "libs/prx/sceUtility/dialog_screen.hpp"

#include <cstdint>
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

} // namespace anypsp::prx

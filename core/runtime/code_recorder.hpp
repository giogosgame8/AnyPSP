#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace anypsp {

class DispatchTable;
class GuestMemory;

/// Code that a program read into memory by itself, with the data it uses for jumps. Games load parts
/// of themselves this way, often several to the same addresses one after another.
struct RecordedCode {
    static constexpr uint32_t kPageSize = 4096;
    struct Page {
        std::array<uint8_t, kPageSize> bytes{};
        std::bitset<kPageSize / 4u> code; ///< the words that are instructions
    };
    std::map<uint32_t, Page> pages; ///< by address
    std::set<uint32_t> entries;     ///< where the program called it

    /// Adds `other` unless the two have different code at the same address.
    bool merge(const RecordedCode& other);
    std::vector<uint8_t> to_file() const;
    /// Throws std::runtime_error when this is not such a file.
    static RecordedCode from_file(std::span<const uint8_t> file);
};

/// Saves the code that runs in the interpreter as `<address>_<checksum>.code`, when the program ends.
/// `anypsp-recomp --modules` makes native code of it.
class CodeRecorder {
public:
    /// `folder` may be empty to save nothing.
    CodeRecorder(std::string folder, const GuestMemory& mem, DispatchTable& dispatch);
    ~CodeRecorder();
    CodeRecorder(const CodeRecorder&) = delete;
    CodeRecorder& operator=(const CodeRecorder&) = delete;

    /// The interpreter runs the code at this address.
    void saw(uint32_t address);
    /// The program may have replaced code.
    void code_changed();
    /// The same for a few bytes in one page, which costs nothing when they are as before.
    void line_changed(uint32_t start, uint32_t size);
    /// Leaves out the code of a loaded module, which is saved as a file of its own.
    void add_module(uint32_t start, uint32_t size) { modules_[start] = size; }
    void remove_module(uint32_t start) { modules_.erase(start); }
    /// What was recorded up to now.
    const std::vector<RecordedCode>& recorded();

private:
    bool in_module(uint32_t address) const;
    RecordedCode::Page* page(uint32_t address);
    void save();

    std::string folder_;
    const GuestMemory& mem_;
    DispatchTable& dispatch_;
    std::map<uint32_t, uint32_t> modules_;
    RecordedCode current_; ///< since the last change
    std::vector<RecordedCode> done_;
};

} // namespace anypsp

#include "runtime/code_recorder.hpp"

#include "mips/decoder.hpp"
#include "runtime/dispatch.hpp"
#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <system_error>

namespace anypsp {
namespace {

constexpr uint32_t kPageMask = ~(RecordedCode::kPageSize - 1u);
constexpr char kMagic[8] = {'A', 'N', 'Y', 'P', 'C', 'O', 'D', 'E'};

CodeRecorder* g_open_recorder = nullptr;

uint32_t word_of(const RecordedCode::Page& page, size_t index) {
    uint32_t word = 0;
    std::memcpy(&word, page.bytes.data() + index * 4u, sizeof(word));
    return word;
}

} // namespace

bool RecordedCode::merge(const RecordedCode& other) {
    for (const auto& [address, page] : other.pages) {
        const auto mine = pages.find(address);
        if (mine == pages.end()) continue;
        const auto code = mine->second.code | page.code;
        for (size_t i = 0; i < code.size(); ++i) {
            if (code[i] && word_of(mine->second, i) != word_of(page, i)) return false;
        }
    }
    for (const auto& [address, page] : other.pages) {
        const auto [mine, added] = pages.emplace(address, page);
        if (!added) mine->second.code |= page.code;
    }
    entries.insert(other.entries.begin(), other.entries.end());
    return true;
}

std::vector<uint8_t> RecordedCode::to_file() const {
    std::vector<uint8_t> file(std::begin(kMagic), std::end(kMagic));
    const auto put = [&](uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) file.push_back(static_cast<uint8_t>(value >> shift));
    };
    put(static_cast<uint32_t>(entries.size()));
    put(static_cast<uint32_t>(pages.size()));
    for (const uint32_t entry : entries) put(entry);
    for (const auto& [address, page] : pages) {
        put(address);
        for (size_t i = 0; i < page.code.size(); i += 32u) {
            uint32_t bits = 0;
            for (size_t bit = 0; bit < 32u; ++bit) bits |= uint32_t{page.code[i + bit]} << bit;
            put(bits);
        }
        file.insert(file.end(), page.bytes.begin(), page.bytes.end());
    }
    return file;
}

RecordedCode RecordedCode::from_file(std::span<const uint8_t> file) {
    const auto take = [&](size_t size) {
        if (file.size() < size) throw std::runtime_error("The file with recorded code is damaged");
        const auto part = file.first(size);
        file = file.subspan(size);
        return part;
    };
    const auto number = [&] {
        const auto part = take(4u);
        return uint32_t{part[0]} | uint32_t{part[1]} << 8 | uint32_t{part[2]} << 16 | uint32_t{part[3]} << 24;
    };
    if (std::memcmp(take(sizeof(kMagic)).data(), kMagic, sizeof(kMagic)) != 0) {
        throw std::runtime_error("This is not a file with recorded code");
    }
    RecordedCode code;
    const uint32_t entry_count = number(), page_count = number();
    for (uint32_t i = 0; i < entry_count; ++i) code.entries.insert(number());
    for (uint32_t i = 0; i < page_count; ++i) {
        Page& page = code.pages[number()];
        for (size_t at = 0; at < page.code.size(); at += 32u) {
            const uint32_t bits = number();
            for (size_t bit = 0; bit < 32u; ++bit) page.code[at + bit] = (bits >> bit & 1u) != 0u;
        }
        const auto bytes = take(kPageSize);
        std::copy(bytes.begin(), bytes.end(), page.bytes.begin());
    }
    return code;
}

CodeRecorder::CodeRecorder(std::string folder, const GuestMemory& mem, DispatchTable& dispatch)
    : folder_(std::move(folder)), mem_(mem), dispatch_(dispatch) {
    if (folder_.empty()) return;
    // Programs also end inside of std::exit, which destroys no local variables.
    static const bool registered = std::atexit([] {
        if (g_open_recorder) g_open_recorder->save();
    }) == 0;
    (void)registered;
    g_open_recorder = this;
    dispatch_.set_recorder(this);
}

CodeRecorder::~CodeRecorder() {
    if (g_open_recorder != this) return;
    save();
    dispatch_.set_recorder(nullptr);
}

bool CodeRecorder::in_module(uint32_t address) const {
    const auto next = modules_.upper_bound(address);
    return next != modules_.begin() && address - std::prev(next)->first < std::prev(next)->second;
}

RecordedCode::Page* CodeRecorder::page(uint32_t address) {
    address &= kPageMask;
    const auto found = current_.pages.find(address);
    if (found != current_.pages.end()) return &found->second;
    const uint8_t* const from = mem_.main_memory(address, RecordedCode::kPageSize);
    if (!from) return nullptr;
    auto& page = current_.pages[address];
    std::copy_n(from, page.bytes.size(), page.bytes.begin());
    return &page;
}

void CodeRecorder::saw(uint32_t address) {
    if (current_.entries.count(address) != 0 || in_module(address) || !mem_.main_memory(address, 4u)) return;
    current_.entries.insert(address);
    std::vector<uint32_t> starts{address};
    while (!starts.empty()) {
        uint32_t pc = starts.back();
        starts.pop_back();
        std::array<std::optional<uint32_t>, 32> high; // by register: the address that `lui` began
        bool ends = false; // after the next instruction, which is in a delay slot
        int zeros = 0;     // in a row: memory that holds nothing
        for (;; pc += 4u) {
            if (in_module(pc) || !mem_.main_memory(pc, 4u)) break;
            if (pc != address && dispatch_.lookup(pc)) break; // native from here on
            auto* const at = page(pc);
            const size_t index = (pc & ~kPageMask) / 4u;
            if (!at || (at->code[index] && !ends)) break;
            const auto insn = mips::decode(word_of(*at, index), pc);
            zeros = word_of(*at, index) == 0u ? zeros + 1 : 0;
            if (insn.op == mips::Op::Unknown || zeros == 16) break;
            at->code[index] = true;
            if (ends) break;
            if (insn.has_delay_slot) {
                const bool jump = insn.op == mips::Op::J || insn.op == mips::Op::Jr;
                const bool to_register = insn.op == mips::Op::Jr || insn.op == mips::Op::Jalr;
                if (!to_register) starts.push_back(insn.branch_target());
                // `beq $zero, $zero` always jumps.
                ends = jump || (insn.op == mips::Op::Beq && insn.rs == insn.rt);
            } else if (insn.op == mips::Op::Lui) {
                high[insn.rt] = uint32_t{insn.imm} << 16;
            } else if (insn.op == mips::Op::Addiu || insn.op == mips::Op::Lw) {
                // Perhaps the addresses of a `switch`, which the recompiler reads.
                if (const auto base = high[insn.rs]) {
                    const uint32_t data = *base + static_cast<uint32_t>(static_cast<int16_t>(insn.imm));
                    page(data);
                    page(data + RecordedCode::kPageSize);
                }
            }
        }
    }
}

void CodeRecorder::code_changed() {
    if (current_.entries.empty()) return;
    const RecordedCode code = std::exchange(current_, {});
    for (auto& other : done_) {
        if (other.merge(code)) return;
    }
    // Code that changes all the time has no end of versions.
    constexpr size_t kMostVersions = 64;
    if (done_.size() < kMostVersions) done_.push_back(code);
}

void CodeRecorder::line_changed(uint32_t start, uint32_t size) {
    const auto found = current_.pages.find(start & kPageMask);
    if (found == current_.pages.end()) return;
    const uint8_t* const now = mem_.main_memory(start, size);
    if (now && std::memcmp(now, found->second.bytes.data() + (start & ~kPageMask), size) != 0) code_changed();
}

const std::vector<RecordedCode>& CodeRecorder::recorded() {
    code_changed();
    return done_;
}

void CodeRecorder::save() {
    g_open_recorder = nullptr;
    std::error_code error;
    for (const auto& code : recorded()) {
        const auto file = code.to_file();
        char name[40];
        std::snprintf(name, sizeof(name), "%08X_%016llX.code", *code.entries.begin(),
                      static_cast<unsigned long long>(code_checksum(file)));
        std::filesystem::create_directories(folder_, error);
        std::ofstream out(std::filesystem::path(folder_) / name, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        if (!out) std::cerr << "[AnyPSP] Cannot save the code " << name << "\n";
    }
}

} // namespace anypsp

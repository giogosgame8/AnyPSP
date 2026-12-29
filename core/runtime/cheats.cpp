#include "runtime/cheats.hpp"

#include "runtime/guest_memory.hpp"

#include <algorithm>
#include <charconv>
#include <optional>

namespace anypsp {
namespace {

using Codes = std::vector<std::pair<uint32_t, uint32_t>>;

constexpr uint32_t kBase = 0x08800000u; // what addresses count from
constexpr uint32_t kEnd = 0x0c000000u;

std::string_view trimmed(std::string_view text) {
    const size_t first = text.find_first_not_of(" \t\r"), last = text.find_last_not_of(" \t\r");
    return first == text.npos ? std::string_view{} : text.substr(first, last - first + 1);
}

/// Calls `use(line, number, begin)` for each line of a text.
template <typename Use>
void each_line(std::string_view text, const Use& use) {
    size_t number = 0;
    for (size_t at = 0; at < text.size(); ++number) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string_view line = text.substr(at, end - at);
        if (number == 0 && line.starts_with("\xEF\xBB\xBF")) line.remove_prefix(3);
        use(trimmed(line), number, at);
        at = end + 1;
    }
}

/// Takes a hexadecimal number off the front.
std::optional<uint32_t> take_number(std::string_view& text) {
    text = trimmed(text);
    if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
    if (error != std::errc{}) return std::nullopt;
    text.remove_prefix(static_cast<size_t>(end - text.data()));
    return value;
}

std::string plain_id(std::string_view id) {
    std::string out;
    for (const char c : id) {
        if (c != '-' && c != ' ' && c != '\t' && c != '\r') out += c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
    }
    return out;
}

/// The lines that belong to the code at `at`, or 0 when it cannot be used.
size_t length_of(const Codes& codes, size_t at) {
    const auto [first, second] = codes[at];
    const size_t left = codes.size() - at;
    const auto need = [&](size_t count) { return count <= left ? count : size_t{0}; };
    switch (first >> 28) {
    case 0x0:
    case 0x1:
    case 0x2:
    case 0xB:
    case 0xC: return 1;
    case 0x3: {
        const uint32_t kind = first >> 20 & 0xffu;
        return kind == 0 || kind > 6 ? 0 : kind >= 5 ? need(2) : 1;
    }
    case 0x4:
    case 0x5:
    case 0x8: return need(2);
    case 0x6: {
        if (left < 2) return 0;
        const auto [form, offset] = codes[at + 1];
        const size_t count = form & 0xffffu;
        if ((form >> 20) != 0 || (form >> 16 & 15u) > 5 || count == 0 || count >= left) return 0;
        for (size_t i = at + 2; i <= at + count; ++i) {
            if (const uint32_t kind = codes[i].first >> 28; kind != 2 && kind != 3) return 0;
            if (const uint32_t kind = codes[i].second >> 28; codes[i].second != 0 && kind != 2 && kind != 3) return 0;
        }
        return count + 1;
    }
    case 0x7: return (second >> 16) <= 5 ? 1 : 0;
    case 0xD: {
        const uint32_t kind = second >> 28;
        if (kind == 1 || kind == 3) return 1;
        if (kind == 0 || kind == 2) return (second >> 20 & 0xffu) <= 3 ? 1 : 0;
        if (kind > 7 || left < 2 || codes[at + 1].second > 2) return 0;
        return 2;
    }
    case 0xE: return (first >> 24 & 15u) <= 1 && (second >> 28) <= 3 ? 1 : 0;
    default: return 0;
    }
}

std::string problem_of(const Codes& codes) {
    for (size_t at = 0; at < codes.size();) {
        const size_t length = length_of(codes, at);
        if (length == 0) return "It has a code that AnyPSP does not know, or a part of one is missing (line " + std::to_string(at + 1) + ").";
        at += length;
    }
    return codes.empty() ? "It has no codes." : "";
}

template <typename T>
bool compare(uint32_t how, T a, T b) {
    return how == 0 ? a == b : how == 1 ? a != b : how == 2 ? a < b : a > b;
}

class Runner {
public:
    explicit Runner(GuestMemory& memory) : memory_(memory) {}
    std::vector<std::pair<uint32_t, uint32_t>> changed;

    std::optional<uint32_t> read(uint32_t address, uint32_t size) const {
        if (!fits(address, size)) return std::nullopt;
        return size == 1 ? memory_.read_u8(address) : size == 2 ? memory_.read_u16(address) : memory_.read_u32(address);
    }
    void write(uint32_t address, uint32_t size, uint32_t value) {
        if (size < 4) value &= (1u << (size * 8u)) - 1u;
        const auto now = read(address, size);
        if (!now || *now == value) return;
        if (size == 1) memory_.write_u8(address, static_cast<uint8_t>(value));
        else if (size == 2) memory_.write_u16(address, static_cast<uint16_t>(value));
        else memory_.write_u32(address, value);
        changed.emplace_back(address, size);
    }

private:
    /// Only the memory of programs, and nothing across a boundary that a PSP could not do either.
    bool fits(uint32_t address, uint32_t size) const {
        return address >= kBase && address < kEnd && address % size == 0 && memory_.main_memory(address, size) != nullptr;
    }
    GuestMemory& memory_;
};

/// Follows a pointer code to the place that it means.
void run_pointer(Runner& runner, const Codes& codes, size_t at) {
    const auto [form, offset] = codes[at + 1];
    auto place = runner.read(kBase + (codes[at].first & 0x0fffffffu), 4);
    const auto step = [&](uint32_t word) {
        const uint32_t distance = word & 0x0fffffffu;
        if (place && word != 0) place = runner.read(word >> 28 == 3 ? *place - distance : *place + distance, 4);
    };
    for (size_t i = at + 2; i <= at + (form & 0xffffu); ++i) {
        step(codes[i].first);
        step(codes[i].second);
    }
    const uint32_t kind = form >> 16 & 15u;
    if (place) runner.write(kind >= 3 ? *place - offset : *place + offset, 1u << (kind % 3u), codes[at].second);
}

} // namespace

Cheats::Cheats(std::string_view text) {
    bool second_game = false;
    size_t games = 0;
    each_line(text, [&](std::string_view line, size_t number, size_t) {
        if (line.starts_with("_S")) second_game = ++games > 1;
        if (second_game || line.size() < 2 || line[0] != '_') return;
        if (line[1] == 'C') {
            cheats_.push_back({std::string(trimmed(line.substr(std::min<size_t>(line.size(), 3)))), line.size() > 2 && line[2] != '0', "", number, {}});
        } else if (line[1] == 'L' && !cheats_.empty()) {
            line.remove_prefix(2);
            const auto first = take_number(line), second = take_number(line);
            if (first && second) cheats_.back().codes.emplace_back(*first, *second);
            else cheats_.back().problem = "One of its lines is not two numbers.";
        } else if (line[1] == 'M' && !cheats_.empty()) {
            cheats_.back().problem = "It is for another program (TempAR).";
        }
    });
    for (Cheat& cheat : cheats_) {
        if (cheat.problem.empty()) cheat.problem = problem_of(cheat.codes);
    }
}

bool Cheats::any_on() const {
    return std::any_of(cheats_.begin(), cheats_.end(), [](const Cheat& c) { return c.on && c.problem.empty(); });
}

std::vector<std::pair<uint32_t, uint32_t>> Cheats::run(const Cheat& cheat, GuestMemory& memory, uint32_t buttons) {
    Runner runner(memory);
    const Codes& codes = cheat.codes;
    for (size_t at = 0; at < codes.size();) {
        const auto [first, second] = codes[at];
        const uint32_t address = kBase + (first & 0x0fffffffu);
        const size_t length = length_of(codes, at);
        if (length == 0) break; // after skipped lines a code can begin where none did before
        size_t skipped = 0;
        switch (first >> 28) {
        case 0x0: runner.write(address, 1, second); break;
        case 0x1: runner.write(address, 2, second); break;
        case 0x2: runner.write(address, 4, second); break;
        case 0x3: {
            const uint32_t kind = first >> 20 & 0xffu, size = kind <= 2 ? 1u : kind <= 4 ? 2u : 4u;
            const uint32_t value = size == 4 ? codes[at + 1].first : first & (size == 1 ? 0xffu : 0xffffu);
            const uint32_t place = kBase + (second & 0x0fffffffu);
            if (const auto now = runner.read(place, size)) runner.write(place, size, kind % 2u != 0 ? *now + value : *now - value);
            break;
        }
        case 0x4:
        case 0x8: {
            uint32_t value = codes[at + 1].first;
            const uint32_t size = first >> 28 == 4 ? 4u : (value >> 16) != 0 ? 2u : 1u;
            const uint32_t step = (second & 0xffffu) * size;
            uint32_t place = address;
            for (uint32_t i = 0; i < second >> 16 && place < kEnd; ++i, place += step, value += codes[at + 1].second) runner.write(place, size, value);
            break;
        }
        case 0x5:
            for (uint32_t i = 0; i < second; ++i) {
                const auto value = runner.read(address + i, 1);
                if (!value) break;
                runner.write(kBase + (codes[at + 1].first & 0x0fffffffu) + i, 1, *value);
            }
            break;
        case 0x6: run_pointer(runner, codes, at); break;
        case 0x7: {
            const uint32_t kind = second >> 16, size = 1u + kind % 2u, value = second & 0xffffu;
            if (const auto now = runner.read(address, size)) runner.write(address, size, kind < 2 ? *now | value : kind < 4 ? *now & value : *now ^ value);
            break;
        }
        case 0xC:
            if (runner.read(address, 4) != second) return std::move(runner.changed);
            break;
        case 0xD: {
            const uint32_t kind = second >> 28;
            if (kind == 1 || kind == 3) {
                const uint32_t wanted = second & 0x0fffffffu;
                if (((buttons & wanted) == wanted) != (kind == 1)) skipped = (first & 0xffu) + 1u;
            } else if (kind == 0 || kind == 2) {
                const auto now = runner.read(address, kind == 0 ? 2u : 1u);
                if (!now || !compare(second >> 20 & 3u, *now, second & (kind == 0 ? 0xffffu : 0xffu))) skipped = 1;
            } else {
                const uint32_t size = 1u << codes[at + 1].second;
                const auto a = runner.read(address, size), b = runner.read(kBase + (second & 0x0fffffffu), size);
                if (!a || !b || !compare(kind - 4u, static_cast<int32_t>(*a), static_cast<int32_t>(*b))) skipped = codes[at + 1].first;
            }
            break;
        }
        case 0xE: {
            const bool byte = (first >> 24 & 15u) == 1;
            const auto now = runner.read(kBase + (second & 0x0fffffffu), byte ? 1u : 2u);
            if (!now || !compare(second >> 28, *now, first & (byte ? 0xffu : 0xffffu))) skipped = first >> 16 & 0xffu;
            break;
        }
        default: break; // 0xB waits, which means nothing for codes that run again and again
        }
        at += length + skipped;
    }
    return std::move(runner.changed);
}

std::string with_cheat(std::string text, const Cheats::Cheat& cheat, bool on) {
    size_t place = text.npos;
    each_line(text, [&](std::string_view, size_t number, size_t at) {
        if (number == cheat.line) place = at;
    });
    const size_t mark = place == text.npos ? place : text.find("_C", place);
    if (mark == text.npos || mark + 2 >= text.size()) return text;
    const char now = text[mark + 2];
    if (now >= '0' && now <= '9') text[mark + 2] = on ? '1' : '0';
    else text.insert(mark + 2, on ? "1" : "0");
    return text;
}

std::string cheats_for_game(std::string_view collection, std::string_view id) {
    const std::string wanted = plain_id(id);
    size_t from = collection.npos, to = collection.size();
    each_line(collection, [&](std::string_view line, size_t, size_t at) {
        if (!line.starts_with("_S") || to != collection.size()) return;
        if (from != collection.npos) to = at;
        else if (plain_id(line.substr(2)) == wanted) from = at;
    });
    return from == collection.npos || wanted.empty() ? std::string{} : std::string(collection.substr(from, to - from));
}

} // namespace anypsp

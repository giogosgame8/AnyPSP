#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace anypsp {

class GuestMemory;

/// Cheats in the text format of CWCheat, a program for the PSP. Written from the public description at
/// https://www.ppsspp.org/docs/reference/cwcheats. Kinds of lines whose meaning that page doubts or leaves
/// open are refused: a cheat with one of them does nothing.
class Cheats {
public:
    struct Cheat {
        std::string name;
        bool on = false;
        std::string problem; ///< why it cannot be used, or empty
        size_t line = 0;     ///< the number of its `_C` line in the text
        std::vector<std::pair<uint32_t, uint32_t>> codes;
    };

    /// Reads the cheats of the first game in the text.
    explicit Cheats(std::string_view text = {});

    const std::vector<Cheat>& all() const { return cheats_; }
    bool any_on() const;

    /// Does what the cheats that are on ask for. `buttons` are those of SceCtrlData. Calls
    /// `changed(address, size)` after each write that changes something.
    template <typename Changed>
    void run(GuestMemory& memory, uint32_t buttons, const Changed& changed) const {
        for (const Cheat& cheat : cheats_) {
            if (!cheat.on || !cheat.problem.empty()) continue;
            for (const auto& [address, size] : run(cheat, memory, buttons)) changed(address, size);
        }
    }

private:
    static std::vector<std::pair<uint32_t, uint32_t>> run(const Cheat& cheat, GuestMemory& memory, uint32_t buttons);

    std::vector<Cheat> cheats_;
};

/// The text with one cheat switched on or off.
std::string with_cheat(std::string text, const Cheats::Cheat& cheat, bool on);

/// The part of a collection for many games that is for this one, or nothing. Dashes in `id` do not matter.
std::string cheats_for_game(std::string_view collection, std::string_view id);

} // namespace anypsp

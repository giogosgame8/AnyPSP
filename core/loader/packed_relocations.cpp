#include "loader/packed_relocations.hpp"

#include "loader/elf_loader.hpp"

#include <algorithm>
#include <bit>
#include <stdexcept>
#include <string>

namespace anypsp::loader {
namespace {

class Reader {
public:
    explicit Reader(std::span<const uint8_t> data) : data_(data) {}
    bool at_end() const { return at_ == data_.size(); }
    uint8_t byte() {
        if (at_end()) throw std::runtime_error("The packed list of relocations ends too early");
        return data_[at_++];
    }
    uint16_t half() {
        const uint8_t low = byte();
        return static_cast<uint16_t>(low | byte() << 8);
    }
    uint32_t word() {
        const uint32_t low = half();
        return low | uint32_t{half()} << 16;
    }
    /// A table of bytes. Its first one is the size, but counts as an entry, too.
    std::vector<uint8_t> table() {
        std::vector<uint8_t> out{byte()};
        while (out.size() < out[0]) out.push_back(byte());
        return out;
    }

private:
    std::span<const uint8_t> data_;
    size_t at_ = 0;
};

/// The numbers for the kinds of relocations are not those of the plain lists.
uint8_t type_of(uint8_t kind) {
    switch (kind) {
    case 0: return R_MIPS_NONE;
    case 1: return R_MIPS_16;
    case 2: return R_MIPS_32;
    case 3:                      // the target of a jump, as data
    case 6:                      // in a jump
    case 7: return R_MIPS_26;    // in a call
    case 4: return R_MIPS_HI16;
    case 5: return R_MIPS_LO16;
    default: throw std::runtime_error("Unknown kind of packed relocation " + std::to_string(kind));
    }
}

[[noreturn]] void bad() { throw std::runtime_error("The packed list of relocations is damaged"); }

} // namespace

std::vector<PackedRelocation> read_packed_relocations(std::span<const uint8_t> list, size_t segment) {
    Reader in(list);
    in.half(); // always 0
    const uint32_t form_bits = in.byte(), kind_bits = in.byte();
    const uint32_t segment_bits = std::max(1, std::bit_width(segment - 1u));
    if (form_bits + kind_bits + segment_bits > 15u) bad();
    const std::vector<uint8_t> forms = in.table(), kinds = in.table();

    std::vector<PackedRelocation> out;
    PackedRelocation now;
    while (!in.at_end()) {
        // From the lowest bits: form, segment, and either the start of a new place or kind and distance.
        const uint16_t command = in.half();
        const uint32_t form_index = command & ((1u << form_bits) - 1u);
        if (form_index >= forms.size()) bad();
        const uint32_t form = forms[form_index], which = command >> form_bits & ((1u << segment_bits) - 1u);
        const uint32_t size = form & 6u;
        if ((form & 1u) == 0) {
            now.segment = which;
            if (size == 0) now.offset = command >> (form_bits + segment_bits);
            else if (size == 4) now.offset = in.word();
            else bad();
            continue;
        }
        const uint32_t kind_index = command >> (form_bits + segment_bits) & ((1u << kind_bits) - 1u);
        if (kind_index >= kinds.size()) bad();
        const int32_t distance = static_cast<int16_t>(command) >> (form_bits + segment_bits + kind_bits);
        if (size == 0) now.offset += static_cast<uint32_t>(distance);
        else if (size == 2) now.offset += static_cast<uint32_t>(distance) << 16 | in.half();
        else if (size == 4) now.offset = in.word();
        else bad();
        const uint32_t low = form & 0x38u;
        if (low == 0) now.low = 0;
        else if (low == 0x10) now.low = static_cast<int16_t>(in.half());
        else if (low != 8) bad(); // 8: the same as before
        now.target = which;
        now.type = type_of(kinds[kind_index]);
        out.push_back(now);
    }
    return out;
}

} // namespace anypsp::loader

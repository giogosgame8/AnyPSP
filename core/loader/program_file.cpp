#include "loader/program_file.hpp"

#include "loader/disc_image.hpp"
#include "loader/param_sfo.hpp"

#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>

namespace anypsp::loader {
namespace {

constexpr std::string_view kElf{"\x7f"
                                "ELF",
                                4};
constexpr std::string_view kPbp{"\0PBP", 4};
constexpr std::string_view kCompressedDisc{"CISO", 4};
constexpr std::string_view kEncrypted{"~PSP", 4};
constexpr std::string_view kEncryptedWrapper{"~SCE", 4};
constexpr const char* kEncryptedMessage =
    "The program is encrypted. AnyPSP cannot decrypt it: use a decrypted copy that you made from your own game.";

bool starts_with(std::span<const uint8_t> data, std::string_view magic) {
    return data.size() >= magic.size() && std::memcmp(data.data(), magic.data(), magic.size()) == 0;
}

bool is_encrypted(std::span<const uint8_t> data) {
    return starts_with(data, kEncrypted) || starts_with(data, kEncryptedWrapper);
}

std::string title_of(std::span<const uint8_t> param_sfo) {
    const auto values = ParamSfo::parse(param_sfo);
    return values ? values->text("TITLE") : std::string();
}

/// Homebrew and PSN games: a header with the offsets of eight files, of which the first is
/// PARAM.SFO and the seventh the program.
ProgramFile open_pbp(std::span<const uint8_t> file) {
    constexpr size_t kOffsets = 8, kParts = 8, kParam = 0, kProgram = 6;
    std::array<uint32_t, kParts + 1> offsets{};
    if (file.size() < kOffsets + kParts * 4u) throw std::runtime_error("The PBP file is damaged");
    for (size_t i = 0; i < kParts * 4u; ++i) offsets[i / 4u] |= uint32_t{file[kOffsets + i]} << (i % 4u * 8u);
    offsets[kParts] = static_cast<uint32_t>(file.size());
    const auto part = [&](size_t index) {
        if (offsets[index] > offsets[index + 1u] || offsets[index + 1u] > file.size()) {
            throw std::runtime_error("The PBP file is damaged");
        }
        return file.subspan(offsets[index], offsets[index + 1u] - offsets[index]);
    };
    const auto program = part(kProgram);
    if (is_encrypted(program)) throw std::runtime_error(kEncryptedMessage);
    if (!starts_with(program, kElf)) throw std::runtime_error("The PBP file holds no program");
    // Sony's own firmware ignores MEMSIZE. Custom firmware gives homebrew more memory with 1 or 2.
    const auto values = ParamSfo::parse(part(kParam));
    return {{program.begin(), program.end()}, title_of(part(kParam)), false, values && values->number("MEMSIZE") != 0};
}

/// The PSP starts EBOOT.BIN. BOOT.BIN is the same program without encryption, but most discs
/// have only zeros there.
ProgramFile open_disc(const std::filesystem::path& path) {
    DiscImage disc(path);
    const auto read = [&](const char* name) -> std::vector<uint8_t> {
        const auto entry = disc.find(name);
        if (!entry || entry->is_directory) return {};
        std::vector<uint8_t> data(entry->size);
        data.resize(disc.read(uint64_t{entry->sector} * DiscImage::kSectorSize, data.data(), data.size()));
        return data;
    };
    bool encrypted = false;
    for (const char* name : {"PSP_GAME/SYSDIR/EBOOT.BIN", "PSP_GAME/SYSDIR/BOOT.BIN"}) {
        auto program = read(name);
        if (starts_with(program, kElf)) return {std::move(program), title_of(read("PSP_GAME/PARAM.SFO")), true};
        encrypted = encrypted || is_encrypted(program);
    }
    throw std::runtime_error(encrypted ? kEncryptedMessage : "The disc holds no PSP program");
}

} // namespace

ProgramFile open_program(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open the file");
    // A disc can be larger than the memory of this computer, so look at the start first.
    constexpr size_t kVolume = 0x8001;
    std::vector<uint8_t> start(kVolume + 5u);
    in.read(reinterpret_cast<char*>(start.data()), static_cast<std::streamsize>(start.size()));
    start.resize(static_cast<size_t>(in.gcount()));
    if (starts_with(start, kCompressedDisc) ||
        (start.size() > kVolume && starts_with(std::span<const uint8_t>(start).subspan(kVolume), "CD001"))) {
        return open_disc(path);
    }
    in.clear();
    in.seekg(0);
    const std::vector<uint8_t> file((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return open_program(std::span<const uint8_t>(file));
}

ProgramFile open_program(std::span<const uint8_t> file) {
    if (starts_with(file, kPbp)) return open_pbp(file);
    if (is_encrypted(file)) throw std::runtime_error(kEncryptedMessage);
    return {{file.begin(), file.end()}, {}, false};
}

} // namespace anypsp::loader

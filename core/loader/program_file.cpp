#include "loader/program_file.hpp"

#include "loader/disc_image.hpp"
#include "loader/param_sfo.hpp"

#include <algorithm>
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
    "The program is encrypted, and AnyPSP has no keys. Put a decrypted copy that you made from your own game beside the disc "
    "image, with the same name and the ending .elf.";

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

// A PBP file has a header with the offsets of eight files, of which the first is PARAM.SFO and the seventh the program.
constexpr size_t kPbpOffsets = 8, kPbpParts = 8, kPbpHeader = kPbpOffsets + kPbpParts * 4u;

/// Where the files in a PBP start, and the end of the last one.
std::array<uint32_t, kPbpParts + 1> pbp_offsets(std::span<const uint8_t, kPbpHeader> header, uint32_t file_size) {
    std::array<uint32_t, kPbpParts + 1> offsets{};
    for (size_t i = 0; i < kPbpParts * 4u; ++i) offsets[i / 4u] |= uint32_t{header[kPbpOffsets + i]} << (i % 4u * 8u);
    offsets[kPbpParts] = file_size;
    return offsets;
}

/// Homebrew and PSN games.
ProgramFile open_pbp(std::span<const uint8_t> file) {
    constexpr size_t kParam = 0, kProgram = 6;
    if (file.size() < kPbpHeader) throw std::runtime_error("The PBP file is damaged");
    const auto offsets = pbp_offsets(file.first<kPbpHeader>(), static_cast<uint32_t>(file.size()));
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

std::vector<uint8_t> read_all(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

/// A file of a disc, or no more than `largest` bytes of it. Empty when it is not there.
std::vector<uint8_t> read_from(DiscImage& disc, const char* name, size_t largest = SIZE_MAX) {
    const auto entry = disc.find(name);
    if (!entry || entry->is_directory) return {};
    std::vector<uint8_t> data(std::min<size_t>(entry->size, largest));
    data.resize(disc.read(uint64_t{entry->sector} * DiscImage::kSectorSize, data.data(), data.size()));
    return data;
}

/// Which file of a disc is its program. The PSP starts EBOOT.BIN. BOOT.BIN is the same program without encryption, but
/// most discs have only zeros there.
struct DiscProgram {
    const char* name = nullptr;
    bool encrypted = false; ///< there is one, but it is encrypted
};
DiscProgram find_disc_program(DiscImage& disc) {
    DiscProgram found;
    for (const char* name : {"PSP_GAME/SYSDIR/EBOOT.BIN", "PSP_GAME/SYSDIR/BOOT.BIN"}) {
        const auto start = read_from(disc, name, 4);
        if (starts_with(start, kElf)) return {name, false};
        found.encrypted = found.encrypted || is_encrypted(start);
    }
    return found;
}

ProgramFile open_disc(const std::filesystem::path& path) {
    DiscImage disc(path);
    const DiscProgram found = find_disc_program(disc);
    if (!found.name && !found.encrypted) throw std::runtime_error("The disc holds no PSP program");
    std::vector<uint8_t> program;
    if (found.name) {
        program = read_from(disc, found.name);
    } else {
        const auto beside = decrypted_program(path);
        if (beside.empty()) throw std::runtime_error(kEncryptedMessage);
        program = read_all(beside);
    }
    return {std::move(program), title_of(read_from(disc, "PSP_GAME/PARAM.SFO")), true};
}

} // namespace

std::filesystem::path decrypted_program(const std::filesystem::path& image) {
    for (const char* type : {".elf", ".prx", ".bin"}) {
        auto path = image;
        path.replace_extension(type);
        std::array<uint8_t, 4> start{};
        std::ifstream in(path, std::ios::binary);
        if (in.read(reinterpret_cast<char*>(start.data()), start.size()) && starts_with(start, kElf)) return path;
    }
    return {};
}

bool lacks_decrypted_program(const std::filesystem::path& image) {
    try {
        DiscImage disc(image);
        const DiscProgram found = find_disc_program(disc);
        return !found.name && found.encrypted && decrypted_program(image).empty();
    } catch (const std::runtime_error&) {
        return false; // damaged, which is something else
    }
}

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
    return open_program(std::span<const uint8_t>(read_all(path)));
}

ProgramFile open_program(std::span<const uint8_t> file) {
    if (starts_with(file, kPbp)) return open_pbp(file);
    if (is_encrypted(file)) throw std::runtime_error(kEncryptedMessage);
    return {{file.begin(), file.end()}, {}, false};
}

std::optional<std::vector<uint8_t>> read_pbp_part(const std::filesystem::path& path, PbpPart part, uint32_t largest) {
    std::ifstream in(path, std::ios::binary);
    std::error_code error;
    const uintmax_t size = std::filesystem::file_size(path, error);
    std::array<uint8_t, kPbpHeader> header{};
    if (error || size > UINT32_MAX || !in.read(reinterpret_cast<char*>(header.data()), header.size()) || !starts_with(header, kPbp)) {
        return std::nullopt;
    }
    const auto offsets = pbp_offsets(header, static_cast<uint32_t>(size));
    const uint32_t start = offsets[static_cast<size_t>(part)], end = offsets[static_cast<size_t>(part) + 1u];
    if (start > end || end > size) return std::nullopt;
    std::vector<uint8_t> data(end - start <= largest ? end - start : 0u);
    in.seekg(start);
    if (!data.empty() && !in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()))) return std::nullopt;
    return data;
}

} // namespace anypsp::loader

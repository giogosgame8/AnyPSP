// Taking a program out of a PBP file or the image of a disc.
#include "loader/param_sfo.hpp"
#include "loader/program_file.hpp"
#include "unit/test_framework.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {

using Files = std::vector<std::pair<std::string, std::string>>;

const std::string kProgram = std::string("\x7f") + "ELF and the rest of a program";
const std::string kEncrypted = "~PSP and the rest of a program";

std::string le32(uint32_t value) {
    std::string out;
    for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<char>(value >> shift));
    return out;
}

std::string param_sfo(const std::string& title, uint32_t memory = 0) {
    anypsp::loader::ParamSfo values;
    values.set_text("TITLE", title, 128);
    if (memory != 0) values.set_number("MEMSIZE", memory);
    const auto data = values.serialize();
    return {data.begin(), data.end()};
}

std::string make_pbp(const std::string& param, const std::string& program) {
    constexpr uint32_t kHeader = 40;
    const auto after_param = static_cast<uint32_t>(kHeader + param.size());
    std::string out("\0PBP\0\0\1\0", 8);
    out += le32(kHeader);
    for (int i = 0; i < 6; ++i) out += le32(after_param); // no icons, pictures or sounds
    out += le32(static_cast<uint32_t>(after_param + program.size()));
    return out + param + program + "data of the program";
}

/// An ISO 9660 image with a folder PSP_GAME that has the folder SYSDIR.
std::string make_disc(const Files& game, const Files& sysdir) {
    constexpr size_t kSector = 2048;
    constexpr uint32_t kRoot = 18, kGame = 19, kSysdir = 20;
    std::string image(21 * kSector, '\0');
    const auto record = [](const std::string& name, uint32_t sector, size_t size, bool folder) {
        const std::string number = le32(sector), length = le32(static_cast<uint32_t>(size));
        std::string out = std::string(1, '\0') + number + std::string(number.rbegin(), number.rend()) + length +
                          std::string(length.rbegin(), length.rend()) + std::string(7, '\1');
        out += folder ? '\2' : '\0';
        out += std::string("\0\0\1\0\0\1", 6) + static_cast<char>(name.size()) + name;
        if (out.size() % 2u == 0u) out += '\0';
        return std::string(1, static_cast<char>(out.size() + 1u)) + out;
    };
    const auto put_folder = [&](uint32_t sector, uint32_t parent, const Files& files, const std::string& folders) {
        std::string records = record(std::string(1, '\0'), sector, kSector, true) + record("\1", parent, kSector, true);
        for (const auto& [name, data] : files) {
            records += record(name + ";1", static_cast<uint32_t>(image.size() / kSector), data.size(), false);
            image += data + std::string(kSector - data.size() % kSector, '\0');
        }
        records += folders;
        image.replace(sector * kSector, records.size(), records);
    };
    const std::string volume = std::string("\1CD001\1", 7);
    image.replace(16 * kSector, volume.size(), volume);
    const std::string root = record(std::string(1, '\0'), kRoot, kSector, true);
    image.replace(16 * kSector + 156, root.size(), root);
    image.replace(17 * kSector, volume.size(), std::string("\xff") + "CD001\1");
    put_folder(kRoot, kRoot, {}, record("PSP_GAME", kGame, kSector, true));
    put_folder(kGame, kRoot, game, record("SYSDIR", kSysdir, kSector, true));
    put_folder(kSysdir, kGame, sysdir, "");
    return image;
}

} // namespace

void run_program_file_tests() {
    const fs::path path = fs::temp_directory_path() /
                          ("anypsp-program-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto open = [&](const std::string& content) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
        return anypsp::loader::open_program(path);
    };
    const auto error = [&](const std::string& content) -> std::string {
        try {
            open(content);
        } catch (const std::runtime_error& ex) {
            return ex.what();
        }
        return {};
    };
    const auto check = [&](const std::string& content, const std::string& title, bool on_disc) {
        const auto program = open(content);
        EXPECT_EQ(std::string(program.executable.begin(), program.executable.end()), kProgram);
        EXPECT_EQ(program.title, title);
        EXPECT_EQ(program.on_disc, on_disc);
    };
    const auto is_encrypted = [&](const std::string& content) {
        return error(content).find("encrypted") != std::string::npos;
    };

    check(kProgram, "", false);
    EXPECT_TRUE(is_encrypted(kEncrypted));

    const std::string param = param_sfo("A title");
    check(make_pbp(param, kProgram), "A title", false);
    check(make_pbp("", kProgram), "", false);
    EXPECT_TRUE(is_encrypted(make_pbp(param, kEncrypted)));
    EXPECT_TRUE(!error(make_pbp(param, "something else")).empty());
    EXPECT_TRUE(!error(make_pbp(param, kProgram).substr(0, 60)).empty());
    EXPECT_TRUE(!error(std::string("\0PBP", 4)).empty());

    const Files game{{"PARAM.SFO", param}};
    check(make_disc(game, {{"BOOT.BIN", kProgram}, {"EBOOT.BIN", kEncrypted}}), "A title", true);
    check(make_disc({}, {{"BOOT.BIN", std::string(30, '\0')}, {"EBOOT.BIN", kProgram}}), "", true);
    EXPECT_TRUE(is_encrypted(make_disc(game, {{"BOOT.BIN", std::string(30, '\0')}, {"EBOOT.BIN", kEncrypted}})));
    EXPECT_TRUE(!error(make_disc(game, {})).empty());

    // Homebrew can ask for more memory. What a disc says about it does not count.
    const auto large = [&](const std::string& content) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << content;
        return anypsp::loader::open_program(path).large_memory;
    };
    EXPECT_TRUE(large(make_pbp(param_sfo("Large", 1), kProgram)));
    EXPECT_TRUE(!large(make_pbp(param, kProgram)));
    EXPECT_TRUE(!large(make_disc({{"PARAM.SFO", param_sfo("Large", 1)}}, {{"EBOOT.BIN", kProgram}})));

    std::error_code ec;
    fs::remove(path, ec);
}

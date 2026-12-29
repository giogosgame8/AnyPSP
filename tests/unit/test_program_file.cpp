// Taking a program out of a PBP file or the image of a disc.
#include "loader/param_sfo.hpp"
#include "loader/program_file.hpp"
#include "unit/disc_fixture.hpp"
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

using namespace disc_fixture;

const std::string kProgram = std::string("\x7f") + "ELF and the rest of a program";
const std::string kEncrypted = "~PSP and the rest of a program";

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

    // A program beside the image, which its owner has decrypted, takes the place of an encrypted one only.
    const auto beside = [&](const char* type, const std::string& content) {
        auto file = path;
        std::ofstream(file.replace_extension(type), std::ios::binary | std::ios::trunc) << content;
        return file;
    };
    using anypsp::loader::lacks_decrypted_program;
    const std::string encrypted = make_disc(game, {{"EBOOT.BIN", kEncrypted}});
    EXPECT_TRUE(is_encrypted(encrypted));
    EXPECT_TRUE(lacks_decrypted_program(path));
    const auto wrong = beside(".elf", kEncrypted);
    EXPECT_TRUE(is_encrypted(encrypted));
    EXPECT_TRUE(lacks_decrypted_program(path));
    const auto right = beside(".bin", kProgram);
    check(encrypted, "A title", true);
    EXPECT_TRUE(!lacks_decrypted_program(path));
    EXPECT_EQ(anypsp::loader::decrypted_program(path), right);
    const auto own = open(make_disc(game, {{"EBOOT.BIN", kProgram + " of the disc"}}));
    EXPECT_EQ(own.executable.size(), kProgram.size() + 12u);
    fs::remove(wrong);
    fs::remove(right);
    EXPECT_TRUE(!lacks_decrypted_program(path));
    open(make_disc(game, {{"BOOT.BIN", kProgram}, {"EBOOT.BIN", kEncrypted}}));
    EXPECT_TRUE(!lacks_decrypted_program(path));
    error("no disc");
    EXPECT_TRUE(!lacks_decrypted_program(path));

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

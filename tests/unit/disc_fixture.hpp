#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

/// Discs that tests make up.
namespace disc_fixture {

using Files = std::vector<std::pair<std::string, std::string>>;

inline std::string le32(uint32_t value) {
    std::string out;
    for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<char>(value >> shift));
    return out;
}

/// An ISO 9660 image with a folder PSP_GAME that has the folder SYSDIR.
inline std::string make_disc(const Files& game, const Files& sysdir) {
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

} // namespace disc_fixture

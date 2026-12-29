#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace anypsp::launcher {

/// What a folder has of the firmware that the PSP's own menu needs. Names are in the PSP's form, such as "/kd/registry.prx".
struct Firmware {
    std::filesystem::path folder; ///< the one with `flash0` or `F0` in it, or empty when there is none
    std::string version;          ///< such as "6.61", or empty when the firmware does not say it
    bool has_settings = false;    ///< there is a `flash1` or `F1`
    std::vector<std::string> missing, encrypted, unreadable;

    bool usable() const { return !folder.empty() && missing.empty() && encrypted.empty() && unreadable.empty(); }
};

/// Looks in `chosen` and in the folders directly in it. It can also be `flash0` or `flash1` itself. Only reads.
Firmware check_firmware(const std::filesystem::path& chosen);

/// The result in plain words, in UTF-8: what is wrong and what to do about it.
std::string describe(const Firmware& firmware);

} // namespace anypsp::launcher

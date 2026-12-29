#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace anypsp::loader {

/// What a user chose in the settings of the PSP's menu and games ask for. Nothing where the file does not say it.
/// The level of parental control is left out: how a PSP turns it into the number that games get is not known.
struct SystemSettings {
    std::optional<std::string> nickname;
    std::optional<uint32_t> adhoc_channel, wlan_power_save, date_format, time_format, time_zone, summer_time;
    std::optional<uint32_t> language, confirm_button;
};

/// Reads the two files in which the menu keeps its settings: the list of categories (`system.ireg`) and their values
/// (`system.dreg`). Only reads; damaged files give fewer settings.
SystemSettings read_system_settings(std::span<const uint8_t> categories, std::span<const uint8_t> values);

} // namespace anypsp::loader

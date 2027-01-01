#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace anypsp::prx {

/// Text that the on-screen keyboard returns when there is no window to type it in.
void set_osk_text(const std::string& text);

/// Without a window, dialogs confirm themselves. This includes questions about deleting saves only
/// when it is set here.
void set_confirm_deletes(bool confirm);

/// Where the PSP's menu keeps its settings, `system.ireg` and `system.dreg`. Without this it is the program's own
/// `flash1:/registry`. Games get the language, the nickname and so on from there.
void set_system_settings_folder(const std::string& folder);
std::filesystem::path system_settings_folder();

/// Minutes from UTC to local time as chosen in the menu, with summer time.
std::optional<int32_t> chosen_time_zone();

/// How dates are written (0 year first, 1 month first, 2 day first) and whether the clock has 12 hours.
uint32_t system_date_format();
/// Any of the numbers in the system settings, by the id that sceUtilityGetSystemParamInt takes.
uint32_t system_setting(uint32_t id);
bool system_clock_has_12_hours();

/// The name of this console in the system settings.
std::string system_nickname();

} // namespace anypsp::prx

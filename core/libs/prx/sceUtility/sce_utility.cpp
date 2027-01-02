#include "libs/prx/sceUtility/sce_utility.hpp"
#include "libs/nid/sha1.hpp"
#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceCtrl/sce_ctrl.hpp"
#include "libs/prx/sceDisplay/sce_display.hpp"
#include "libs/prx/sceIo/sce_io.hpp"
#include "libs/prx/sceKernel/kernel_threadman.hpp"
#include "libs/prx/sceKernel/module_manager.hpp"
#include "libs/prx/sceNetAdhoc/adhoc.hpp"
#include "libs/prx/sceNetInet/inet.hpp"
#include "libs/prx/sceUtility/dialog_screen.hpp"
#include "libs/prx/sceUtility/on_screen_keyboard.hpp"
#include "libs/prx/sceUtility/savedata.hpp"
#include "loader/system_settings.hpp"
#include "runtime/cpu_context.hpp"
#include "runtime/guest_memory.hpp"
#include "runtime/host_sleep.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace anypsp::prx {
namespace {

// System parameter overrides; the getters fall back to the built-in defaults
// below when a parameter has not been changed through SetSystemParam*.
std::unordered_map<uint32_t, uint32_t> g_sys_param_int;

/// Name and key that a program leaves for signing in to a wireless network, given back as they came. JPCSP documents them.
std::string g_auth_name, g_auth_key;
constexpr uint32_t kAuthTextSize = 64;

void set_auth_text(CpuContext* ctx, std::string& text) {
    if (ctx->r[4] != 0) text = ctx->mem->read_cstr(ctx->r[4], kAuthTextSize - 1u);
    ctx->r[2] = 0;
}
void get_auth_text(CpuContext* ctx, const std::string& text) {
    if (ctx->r[4] != 0) ctx->mem->write_block(ctx->r[4], text.c_str(), text.size() + 1u);
    ctx->r[2] = 0;
}
void set_auth_name(CpuContext* ctx) { set_auth_text(ctx, g_auth_name); }
void get_auth_name(CpuContext* ctx) { get_auth_text(ctx, g_auth_name); }
void set_auth_key(CpuContext* ctx) { set_auth_text(ctx, g_auth_key); }
void get_auth_key(CpuContext* ctx) { get_auth_text(ctx, g_auth_key); }

constexpr uint32_t kErrStringTooLong = 0x80110102u;
constexpr uint32_t kErrNoSuchParam = 0x80110103u;
constexpr uint32_t kErrBadChannel = 0x80110104u;
constexpr uint32_t kAdhocChannel = 2, kWlanPowerSave = 3;
constexpr uint32_t kNickname = 1; // the only text; 2 to 10 are numbers

std::string g_settings_folder;
std::optional<loader::SystemSettings> g_menu_settings;

/// What the user chose in the PSP's menu, if there is one.
const loader::SystemSettings& menu_settings() {
    if (g_menu_settings) return *g_menu_settings;
    const auto read = [](const std::string& name) {
        std::vector<uint8_t> file;
        if (g_settings_folder.empty()) {
            if (vfs_read_file("flash1:/registry/" + name, file) != 0) file.clear();
        } else {
            std::ifstream in(std::filesystem::path(g_settings_folder) / name, std::ios::binary);
            file.assign(std::istreambuf_iterator<char>(in), {});
        }
        return file;
    };
    g_menu_settings = loader::read_system_settings(read("system.ireg"), read("system.dreg"));
    return *g_menu_settings;
}

bool is_number_param(uint32_t id) { return id > kNickname && id <= 10; }

uint32_t system_param_default(uint32_t id) {
    const auto& chosen = menu_settings();
    switch (id) {
    case 2: return chosen.adhoc_channel.value_or(0);
    case 3: return chosen.wlan_power_save.value_or(0);
    case 4: return chosen.date_format.value_or(0); // YYYYMMDD
    case 5: return chosen.time_format.value_or(0); // 24 hours
    case 6: return chosen.time_zone.value_or(0);
    case 7: return chosen.summer_time.value_or(0);
    case 8: return chosen.language.value_or(1);       // English
    case 9: return chosen.confirm_button.value_or(1); // cross
    case 10: return 9; // parental control level
    default: return 0;
    }
}

uint32_t system_param(uint32_t id) {
    const auto it = g_sys_param_int.find(id);
    return it != g_sys_param_int.end() ? it->second : system_param_default(id);
}

void sceUtilityGetSystemParamInt(CpuContext* ctx) {
    const uint32_t id = ctx->r[4];
    if (!is_number_param(id)) { ctx->r[2] = kErrNoSuchParam; return; }
    ctx->mem->write_u32(ctx->r[5], system_param(id));
    ctx->r[2] = 0;
}

void sceUtilityGetSystemParamString(CpuContext* ctx) {
    if (ctx->r[4] != kNickname) { ctx->r[2] = kErrNoSuchParam; return; }
    const std::string name = system_nickname();
    if (static_cast<int32_t>(ctx->r[6]) <= static_cast<int32_t>(name.size())) {
        ctx->r[2] = kErrStringTooLong;
        return;
    }
    ctx->mem->write_block(ctx->r[5], name.c_str(), name.size() + 1);
    ctx->r[2] = 0;
}

// Programs can change these two only, and no text at all (PPSSPP and JPCSP, for texts JPCSP alone).
void sceUtilitySetSystemParamInt(CpuContext* ctx) {
    const uint32_t id = ctx->r[4], value = ctx->r[5];
    if (id != kAdhocChannel && id != kWlanPowerSave) { ctx->r[2] = kErrNoSuchParam; return; }
    if (id == kAdhocChannel && value != 0 && value != 1 && value != 6 && value != 11) { ctx->r[2] = kErrBadChannel; return; }
    g_sys_param_int[id] = value;
    ctx->r[2] = 0;
}

void sceUtilitySetSystemParamString(CpuContext* ctx) { ctx->r[2] = kErrNoSuchParam; }

// Optional system libraries. Only their numbers are kept: the libraries themselves are always there. The numbers,
// what needs what, and the errors are those of PPSSPP (sceUtility.cpp). Modules for sound and video are in one list
// with the others: LoadAvModule(n) and LoadModule(0x300 + n) mean the same one.
constexpr uint32_t kErrModuleUnknown = 0x80111101u, kErrModuleLoaded = 0x80111102u, kErrModuleNotLoaded = 0x80111103u;
constexpr uint32_t kErrAvModuleUnknown = 0x80110F01u, kErrAvModuleLoaded = 0x80110F02u, kErrAvModuleNotLoaded = 0x80110F03u;
constexpr uint32_t kErrLibraryNotFound = 0x8002013Cu;
constexpr uint32_t kFirstAvModule = 0x300, kAvModules = 8;
constexpr uint64_t kModuleLoadMicroseconds = 1000;

// What PPSSPP lists as needed, and nothing else: httpModuleDeps {0x102, 0x103, 0x104}, sslModuleDeps {0x102},
// httpStorageModuleDeps {0x100, 0x102, 0x103, 0x104, 0x105}, atrac3PlusModuleDeps, mpegBaseModuleDeps and mp4ModuleDeps
// {0x300}. It says that "some games, like Kamen Rider Climax Heroes OOO, require an error". JPCSP has only 0x108 with 0x105.
const std::map<uint32_t, std::vector<uint32_t>> kModulesAndNeeds = {
    {0x100, {}}, {0x101, {}}, {0x102, {}}, {0x103, {}}, {0x104, {}},
    {0x105, {0x102, 0x103, 0x104}}, // HTTP: inet, parse URI, parse HTTP
    {0x106, {0x102}},               // SSL: inet
    {0x107, {}},
    {0x108, {0x100, 0x102, 0x103, 0x104, 0x105}}, // HTTP storage
    {0x200, {}}, {0x201, {}}, {0x202, {}}, {0x203, {}}, {0x2ff, {}}, {0x300, {}}, {0x301, {}},
    {0x302, {0x300}}, {0x303, {0x300}}, // ATRAC3+ and MPEG: AVCODEC
    {0x304, {}}, {0x305, {}}, {0x306, {}}, {0x307, {}},
    {0x308, {0x300}}, // MP4
    {0x3fe, {}}, {0x3ff, {}}, {0x400, {}}, {0x401, {}}, {0x402, {}}, {0x403, {}}, {0x500, {}}, {0x600, {}}, {0x601, {}},
};

/// The modules that the running program has loaded. The next program starts without them.
std::set<uint32_t>& loaded_modules() {
    static std::set<uint32_t> loaded;
    static uint32_t known = 0;
    if (std::exchange(known, program_number()) != program_number()) loaded.clear();
    return loaded;
}

uint32_t load_error(uint32_t number, bool av) {
    const auto module = kModulesAndNeeds.find(number);
    if (module == kModulesAndNeeds.end()) return av ? kErrAvModuleUnknown : kErrModuleUnknown;
    auto& loaded = loaded_modules();
    if (loaded.contains(number)) return av ? kErrAvModuleLoaded : kErrModuleLoaded;
    const auto& needs = module->second;
    if (!std::all_of(needs.begin(), needs.end(), [&](uint32_t other) { return loaded.contains(other); }))
        return kErrLibraryNotFound;
    loaded.insert(number);
    return 0;
}

uint32_t unload_error(uint32_t number, bool av) {
    if (!kModulesAndNeeds.contains(number)) return av ? kErrAvModuleUnknown : kErrModuleUnknown;
    return loaded_modules().erase(number) != 0u ? 0u : av ? kErrAvModuleNotLoaded : kErrModuleNotLoaded;
}

/// Reading a module from the PSP's flash memory lets other threads run, and so does unloading.
void module_delay(CpuContext* ctx) {
    if (ctx->r[2] != 0u || !guest_runtime_active() || guest_wait_error() != 0u) return;
    guest_delay_us(ctx, kModuleLoadMicroseconds);
    ctx->r[2] = 0u;
}

void sceUtilityLoadModule(CpuContext* ctx) {
    ctx->r[2] = load_error(ctx->r[4], false);
    module_delay(ctx);
}
void sceUtilityUnloadModule(CpuContext* ctx) {
    ctx->r[2] = unload_error(ctx->r[4], false);
    module_delay(ctx);
}
void sceUtilityLoadAvModule(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] < kAvModules ? load_error(kFirstAvModule + ctx->r[4], true) : kErrAvModuleUnknown;
    module_delay(ctx);
}
void sceUtilityUnloadAvModule(CpuContext* ctx) {
    ctx->r[2] = ctx->r[4] < kAvModules ? unload_error(kFirstAvModule + ctx->r[4], true) : kErrAvModuleUnknown;
    module_delay(ctx);
}
/// Files of the firmware behind two of the numbers. A program can look for them with sceKernelGetModuleIdList, as
/// Driver 76 does (PPSSPP).
std::span<const std::string_view> net_module_files(uint32_t number) {
    static constexpr std::string_view kCommon[] = {"ifhandle.prx", "pspnet.prx"};
    static constexpr std::string_view kAdhoc[] = {"pspnet_adhoc.prx", "pspnet_adhocctl.prx", "pspnet_adhoc_matching.prx",
                                                  "pspnet_adhoc_download.prx", "pspnet_adhoc_discover.prx"};
    if (number == 1u) return kCommon;
    if (number == 2u) return kAdhoc;
    return {};
}
// These always succeed: no source tells when a PSP refuses. The libraries are there anyway.
void sceUtilityLoadNetModule(CpuContext* ctx) {
    list_provided_modules(net_module_files(ctx->r[4]));
    ctx->r[2] = 0;
    module_delay(ctx);
}
void sceUtilityUnloadNetModule(CpuContext* ctx) {
    unlist_provided_modules(ctx, net_module_files(ctx->r[4]));
    ctx->r[2] = 0;
    module_delay(ctx);
}
void sceUtilityLoadUsbModule(CpuContext* ctx) { ctx->r[2] = 0; }
void sceUtilityUnloadUsbModule(CpuContext* ctx) { ctx->r[2] = 0; }

// ---------------------------------------------------------------------------
// Dialogs. The PSP runs one at a time, and all of them share its state: every call but
// InitStart fails unless the program started that type last. The program calls Update once a
// frame while the dialog runs. AnyPSP draws dialogs over the picture in its window; without a
// window the first choice is taken after a while. Error codes and times as recorded on hardware
// (pspautotests utility).
// ---------------------------------------------------------------------------
constexpr uint32_t kErrInvalidStatus = 0x80110001u;
constexpr uint32_t kErrInvalidSize = 0x80110004u;
constexpr uint32_t kErrWrongType = 0x80110005u;
constexpr uint32_t kErrMessageOptions = 0x80110501u;
constexpr uint32_t kErrMessageCode = 0x80110502u;
constexpr uint32_t kErrNoBrowserMemory = 0x800200d9u;
constexpr uint32_t kCancelled = 1;

constexpr uint32_t kResultOffset = 28; // in every dialog's parameters
constexpr uint32_t kOpeningUpdates = 8;
constexpr uint32_t kAutomaticUpdates = 120;

enum class DialogType {
    None, Message, Keyboard, SaveData, Network, GameSharing, Screenshot, DataInstall, Signin, Install,
};
enum DialogStatus : uint32_t { StatusNone, StatusInit, StatusRunning, StatusFinished, StatusShutdown, StatusWaiting };

struct Dialog {
    DialogType type = DialogType::None;
    DialogStatus status = StatusNone;
    uint32_t param = 0;
    uint32_t size = 0;
    uint64_t ready_at = 0;    // end of StatusInit or StatusShutdown, as in host_now_us()
    uint32_t updates = 0;     // since StatusRunning began
    uint32_t updates_left = 0; // until the dialog has closed, 0 while it is open
    uint32_t result = 0;
    std::optional<uint32_t> button; // for the message dialog
    bool cross_confirms = true;
    uint32_t buttons = 0; // held at the last update
    DialogScreen screen;
    std::optional<SavedataDialog> savedata;
    OnScreenKeyboard keyboard;
    bool connecting = false; // of the network dialog
    std::optional<DataInstall> install;
};
Dialog g_dialog;
std::string g_osk_text;
bool g_confirm_deletes = false;

uint32_t param_word(CpuContext* ctx, uint32_t offset) { return ctx->mem->read_u32(g_dialog.param + offset); }

// Message dialog: SceUtilityMsgDialogParams.
constexpr uint32_t kMessageResult = 48, kMessageMode = 52, kMessageError = 56, kMessageText = 60;
constexpr uint32_t kMessageOptions = 572, kMessageButton = 576;
constexpr uint32_t kMessageSizeV2 = 580, kMessageSizeV3 = 708;
constexpr uint32_t kOptionYesNo = 0x10, kOptionDefaultNo = 0x100, kKnownOptions = 0x1ff;
constexpr uint32_t kButtonYes = 1, kButtonNo = 2, kButtonBack = 3;

/// Problem with what the program wants to show, or 0.
uint32_t message_error(CpuContext* ctx) {
    const bool is_error = param_word(ctx, kMessageMode) == 0;
    if (g_dialog.size >= (is_error ? kMessageSizeV3 : kMessageSizeV2) &&
        (param_word(ctx, kMessageOptions) & ~kKnownOptions) != 0) {
        return kErrMessageOptions;
    }
    return is_error && static_cast<int32_t>(param_word(ctx, kMessageError)) >= 0 ? kErrMessageCode : 0u;
}

void open_message(CpuContext* ctx) {
    Dialog& d = g_dialog;
    if (const uint32_t error = message_error(ctx)) {
        d.result = error;
        d.updates_left = kOpeningUpdates + 1;
        return;
    }
    ctx->mem->write_u32(d.param + kMessageResult, 0u);
    const uint32_t options = d.size >= kMessageSizeV2 ? param_word(ctx, kMessageOptions) : 0u;
    d.screen.title = "Message";
    if (param_word(ctx, kMessageMode) == 0) {
        char code[32];
        std::snprintf(code, sizeof(code), "Error %08X", param_word(ctx, kMessageError));
        d.screen.text = code;
    } else {
        d.screen.text = ctx->mem->read_cstr(d.param + kMessageText, 512);
    }
    d.screen.choices = {"OK"};
    if (options & kOptionYesNo) d.screen.choices = {"Yes", "No"};
    d.screen.selected = (options & kOptionYesNo) && (options & kOptionDefaultNo) ? 1u : 0u;
}

void close_dialog(uint32_t result) {
    g_dialog.result = result;
    // It closes as fast as it opened.
    g_dialog.updates_left = std::max(1u, kOpeningUpdates - std::min(g_dialog.updates, kOpeningUpdates));
}

void message_answered(DialogAnswer answer) {
    const bool yes_no = g_dialog.screen.choices.size() == 2;
    g_dialog.button = answer == DialogAnswer::Cancel ? kButtonBack
                      : (yes_no && g_dialog.screen.selected == 1 ? kButtonNo : kButtonYes);
    close_dialog(0);
}

// On-screen keyboard: SceUtilityOskParams and its SceUtilityOskData.
constexpr uint32_t kOskCount = 48, kOskData = 52, kOskState = 56;
constexpr uint32_t kOskVisible = 3, kOskFinished = 5; // PspUtilityOskState
constexpr uint32_t kOskInputTypes = 16;
constexpr uint32_t kOskLines = 20, kOskDescription = 28, kOskInText = 32, kOskOutLength = 36, kOskOutText = 40;
constexpr uint32_t kOskResult = 44, kOskLimit = 48;
constexpr uint32_t kOskCancelled = 1, kOskConfirmed = 2; // 0: nothing entered yet

std::u16string read_text16(CpuContext* ctx, uint32_t addr) {
    std::u16string text;
    while (addr != 0 && text.size() < 1024) {
        const uint16_t c = ctx->mem->read_u16(addr + static_cast<uint32_t>(text.size() * 2));
        if (c == 0) break;
        text += static_cast<char16_t>(c);
    }
    return text;
}

size_t keyboard_room(CpuContext* ctx, uint32_t data) {
    const uint32_t length = ctx->mem->read_u32(data + kOskOutLength);
    const uint32_t limit = ctx->mem->read_u32(data + kOskLimit);
    const uint32_t room = length > 0 ? length - 1 : 0u;
    return limit > 0 ? std::min(room, limit) : room;
}

void open_keyboard(CpuContext* ctx) {
    Dialog& d = g_dialog;
    const uint32_t data = param_word(ctx, kOskData);
    d.keyboard.open(read_text16(ctx, ctx->mem->read_u32(data + kOskInText)), keyboard_room(ctx, data),
                    ctx->mem->read_u32(data + kOskLines), buttons_beside_text(),
                    ctx->mem->read_u32(data + kOskInputTypes));
    ctx->mem->write_u32(d.param + kOskState, kOskVisible);
    load_original_keyboard();
    (void)take_window_text(); // typed before the dialog opened
}

/// Writes the entered text into every field; programs use one.
void finish_keyboard(CpuContext* ctx, bool cancelled, const std::u16string& entered) {
    const uint32_t count = param_word(ctx, kOskCount), first = param_word(ctx, kOskData);
    for (uint32_t i = 0; i < std::min(count, 16u); ++i) {
        const uint32_t data = first + i * 52;
        const uint32_t out = ctx->mem->read_u32(data + kOskOutText);
        const std::u16string before = read_text16(ctx, ctx->mem->read_u32(data + kOskInText));
        const std::u16string text = (i == 0 ? entered : before).substr(0, keyboard_room(ctx, data));
        if (out != 0 && !cancelled && ctx->mem->read_u32(data + kOskOutLength) != 0) {
            for (size_t c = 0; c <= text.size(); ++c) {
                ctx->mem->write_u16(out + static_cast<uint32_t>(c * 2), c < text.size() ? text[c] : u'\0');
            }
        }
        // Also when the text is the same: games offer a name and expect that it can be accepted.
        ctx->mem->write_u32(data + kOskResult, cancelled ? kOskCancelled : kOskConfirmed);
    }
    ctx->mem->write_u32(g_dialog.param + kOskState, kOskFinished);
    close_dialog(cancelled ? kCancelled : 0u);
}

void update_keyboard(CpuContext* ctx, bool automatic) {
    Dialog& d = g_dialog;
    const uint32_t data = param_word(ctx, kOskData);
    if (automatic) {
        std::u16string text = d.keyboard.text();
        if (!g_osk_text.empty()) text.assign(g_osk_text.begin(), g_osk_text.end());
        else if (text.empty()) text = u"AnyPSP";
        finish_keyboard(ctx, false, text);
        return;
    }
    for (const char c : take_window_text()) {
        if (c == '\r' || c == 0x1b) { finish_keyboard(ctx, c == 0x1b, d.keyboard.text()); return; }
        if (c == '\b') d.keyboard.erase();
        else if (c >= 0x20 && c < 0x7f) d.keyboard.type(static_cast<char16_t>(c));
    }
    const DialogAnswer answer = d.keyboard.update(buttons_beside_text(), d.cross_confirms);
    if (answer != DialogAnswer::Pending) {
        finish_keyboard(ctx, answer == DialogAnswer::Cancel, d.keyboard.text());
        return;
    }
    KeyboardPicture picture =
        d.keyboard.picture(read_text16(ctx, ctx->mem->read_u32(data + kOskDescription)), d.cross_confirms);
    // The language at data + 8 is that of the characters to enter: games in English ask for Japanese there.
    picture.language = param_word(ctx, 4);
    show_keyboard(picture);
}

// Network dialog: SceUtilityNetconfParam. The numbers of the actions are those of the PSPSDK, the last two those of
// PPSSPP. What the dialog looks like and how long it stays has not been recorded.
constexpr uint32_t kNetworkAction = 48, kNetworkGroup = 52;
constexpr uint32_t kCircle = 0x2000, kCross = 0x4000; // as in SceCtrlData
enum NetworkAction : uint32_t {
    kConnectAccessPoint = 0, kShowStatus = 1, kConnectAdhoc = 2, kConnectLastAccessPoint = 3, kCreateAdhoc = 4, kJoinAdhoc = 5,
};
constexpr uint32_t kAdhocBusy = 0x80410b10u;

uint32_t call_library(CpuContext* ctx, const char* library, const char* name, std::initializer_list<uint32_t> arguments) {
    uint32_t reg = 4;
    for (const uint32_t value : arguments) ctx->r[reg++] = value;
    ctx->nids->lookup(library, nid::compute_nid(name))->handler(ctx);
    return ctx->r[2];
}

/// Looks for the group and joins it once another console is in it, as PPSSPP does. Returns 0 while that goes on.
uint32_t join_group(CpuContext* ctx, uint32_t name_address) {
    Dialog& d = g_dialog;
    if (d.connecting) return 0;
    adhoc::GroupName name{};
    const std::string text = ctx->mem->read_cstr(name_address, static_cast<uint32_t>(name.size()));
    std::copy_n(text.begin(), std::min(text.size(), name.size()), name.begin());
    uint32_t result = kAdhocBusy;
    const auto groups = adhoc::groups_around();
    const auto found = std::find_if(groups.begin(), groups.end(), [&](const adhoc::Group& group) {
        return group.name == name && group.mode == adhoc::GroupMode::Normal;
    });
    if (found != groups.end()) {
        constexpr uint32_t kScanInfoSize = 32; // SceNetAdhocctlScanInfo has 28 bytes
        ctx->r[29] -= kScanInfoSize;
        const uint32_t info = ctx->r[29];
        for (uint32_t at = 0; at < kScanInfoSize; at += 4) ctx->mem->write_u32(info + at, 0);
        ctx->mem->write_u32(info + 4u, found->channel);
        ctx->mem->write_block(info + 8u, found->name.data(), found->name.size());
        adhoc::write_mac(*ctx->mem, info + 16u, found->id);
        result = call_library(ctx, "sceNetAdhocctl", "sceNetAdhocctlJoin", {info});
        ctx->r[29] += kScanInfoSize;
        d.connecting = result == 0;
    } else if (inet::access_in_use()) {
        return kCancelled; // the radio is taken
    } else {
        result = call_library(ctx, "sceNetAdhocctl", "sceNetAdhocctlScan", {});
    }
    return result == kAdhocBusy ? 0u : result; // the scan before still runs
}

/// Connects and shows that; O cancels. Ends when the connection is there or cannot be.
void update_network(CpuContext* ctx, uint32_t pressed) {
    Dialog& d = g_dialog;
    const auto close = [&](uint32_t result) {
        d.result = result;
        d.updates_left = 1;
    };
    const uint32_t action = param_word(ctx, kNetworkAction);
    // Only PPSSPP connects for kShowStatus; JPCSP does nothing there. What a PSP shows is not known.
    const bool access_point = action == kConnectAccessPoint || action == kShowStatus || action == kConnectLastAccessPoint;
    if (!access_point && action != kConnectAdhoc && action != kCreateAdhoc && action != kJoinAdhoc) return close(kCancelled);
    if (access_point ? inet::access_connected() : adhoc::connected()) return close(0);
    const uint32_t group = access_point ? 0u : param_word(ctx, kNetworkGroup);
    uint32_t error = 0;
    if (action == kJoinAdhoc) {
        error = group != 0 ? join_group(ctx, group) : kCancelled;
    } else if (!std::exchange(d.connecting, true)) {
        if (access_point) error = inet::access_initialized() ? inet::access_connect(ctx, 1) : kCancelled;
        else if (group == 0) error = kCancelled;
        else if (action == kCreateAdhoc) error = call_library(ctx, "sceNetAdhocctl", "sceNetAdhocctlCreate", {group});
        else error = adhoc::start_connecting(ctx, group);
    }
    if (error != 0) return close(kCancelled); // as if the user had left it
    d.screen.title = "Network";
    d.screen.text = "Connecting...";
    d.screen.hint = d.cross_confirms ? "O: cancel" : "X: cancel";
    if (access_point && inet::access_idle()) return close(kCancelled);
    if ((pressed & (d.cross_confirms ? kCircle : kCross)) != 0) close(kCancelled);
}

// Installing data from the disc on the memory stick.
constexpr uint32_t kInstallMode = 48, kInstallShowsProgress = 1;
constexpr uint32_t kErrInstallMode = 0x80111908u;

/// The names and sizes of the files in a folder; nothing when it is missing.
std::vector<DataInstall::File> files_in(CpuContext* ctx, const std::string& folder) {
    constexpr uint32_t kPathRoom = 64, kEntrySize = 352, kSizeOffset = 8, kNameOffset = 88, kFolderBit = 0x1000;
    std::vector<DataInstall::File> files;
    const uint32_t stack = ctx->r[29];
    const uint32_t path = stack - kPathRoom, entry = path - kEntrySize;
    ctx->r[29] = entry;
    ctx->mem->write_block(path, folder.c_str(), folder.size() + 1u);
    const uint32_t handle = call_library(ctx, "IoFileMgrForUser", "sceIoDopen", {path});
    if (static_cast<int32_t>(handle) >= 0) {
        for (uint32_t at = 0; at < kEntrySize; at += 4) ctx->mem->write_u32(entry + at, 0);
        while (static_cast<int32_t>(call_library(ctx, "IoFileMgrForUser", "sceIoDread", {handle, entry})) > 0) {
            if ((ctx->mem->read_u32(entry) & kFolderBit) != 0) continue;
            const uint64_t size = ctx->mem->read_u32(entry + kSizeOffset) |
                                  uint64_t{ctx->mem->read_u32(entry + kSizeOffset + 4u)} << 32u;
            files.push_back({ctx->mem->read_cstr(entry + kNameOffset, 255), size});
        }
        call_library(ctx, "IoFileMgrForUser", "sceIoDclose", {handle});
    }
    ctx->r[29] = stack;
    return files;
}

/// Copies a part at each call. In the mode that shows something a PSP asks first and then shows how far it is, as
/// JPCSP has it. That look is not documented, so AnyPSP does not ask and uses its own plain box.
void update_install(CpuContext* ctx, uint32_t pressed) {
    Dialog& d = g_dialog;
    const auto close = [&](uint32_t result) {
        d.result = result;
        d.updates_left = 1;
    };
    const auto mode = static_cast<int32_t>(param_word(ctx, kInstallMode));
    if (mode > static_cast<int32_t>(kInstallShowsProgress)) return close(kErrInstallMode);
    if (!d.install) {
        d.install.emplace(d.param, files_in(ctx, DataInstall::kFolder));
        // PPSSPP lets InitStart fail then, which does not come from a PSP. Here it ends as if the user had left it.
        if (d.install->empty()) return close(kCancelled);
    }
    if (const auto result = d.install->update(ctx)) return close(*result);
    if (mode != static_cast<int32_t>(kInstallShowsProgress)) return;
    d.screen.title = "Install";
    d.screen.text = "Installing... " + std::to_string(d.install->percent()) + "%";
    d.screen.hint = d.cross_confirms ? "O: cancel" : "X: cancel";
    if ((pressed & (d.cross_confirms ? kCircle : kCross)) != 0) close(kCancelled);
}

// Screenshots: SceUtilityScreenshotParams as JPCSP documents it. Only JPCSP saves a picture, PPSSPP just ends. Waiting in
// kShotGoesOn is in both.
constexpr uint32_t kShotMode = 48, kShotSaves = 1, kShotGoesOn = 100;

void update_screenshot(CpuContext* ctx) {
    Dialog& d = g_dialog;
    const uint32_t mode = param_word(ctx, kShotMode);
    if (mode == kShotGoesOn) { // until sceUtilityScreenshotContStart
        d.status = StatusWaiting;
        return;
    }
    // The other modes ask the user for a name or show what there is: as if the user had left them.
    d.result = mode == kShotSaves && save_screenshot(ctx, d.param) ? 0u : kCancelled;
    d.updates_left = 1;
}

// Starting a program that the game has put on the memory stick: SceUtilityInstallParams and what follows are from JPCSP.
// How a PSP checks the program with the key in the parameters is not known, so nothing is checked.
constexpr uint32_t kInstallProgram = 52, kInstallProgramSize = 13;

void update_program_start(CpuContext* ctx) {
    Dialog& d = g_dialog;
    constexpr uint32_t kPathRoom = 64, kStatRoom = 96;
    const std::string path = "ms0:/PSP/GAME/" + ctx->mem->read_cstr(d.param + kInstallProgram, kInstallProgramSize) + "/EBOOT.PBP";
    const uint32_t stack = ctx->r[29];
    const uint32_t name = stack - kPathRoom, stat = name - kStatRoom;
    ctx->r[29] = stat;
    ctx->mem->write_block(name, path.c_str(), path.size() + 1u);
    const bool there = call_library(ctx, "IoFileMgrForUser", "sceIoGetstat", {name, stat}) == 0;
    if (there) call_library(ctx, "LoadExecForUser", "sceKernelLoadExec", {name, 0u}); // does not come back when it works
    ctx->r[29] = stack;
    d.result = kCancelled;
    d.updates_left = 1;
}

void update_open_dialog(CpuContext* ctx) {
    Dialog& d = g_dialog;
    const uint32_t held = get_ctrl_buttons();
    const uint32_t pressed = held & ~std::exchange(d.buttons, held);
    const bool automatic = !has_display_window() && d.updates >= kAutomaticUpdates;
    switch (d.type) {
    case DialogType::Message: {
        auto answer = answer_dialog(d.screen, pressed, d.cross_confirms);
        if (automatic) answer = DialogAnswer::Confirm;
        if (answer != DialogAnswer::Pending) message_answered(answer);
        break;
    }
    case DialogType::Keyboard: update_keyboard(ctx, automatic); break;
    case DialogType::SaveData:
        if (const auto result = d.savedata->update(ctx, pressed)) {
            d.result = *result;
            d.updates_left = 1;
        }
        return; // draws for itself
    case DialogType::Network: update_network(ctx, pressed); break;
    case DialogType::DataInstall: update_install(ctx, pressed); break;
    case DialogType::Screenshot: update_screenshot(ctx); return;
    case DialogType::Install: update_program_start(ctx); return;
    default: // there is no store and nothing to install: as if the user had left it
        d.result = kCancelled;
        d.updates_left = 1;
        return;
    }
    const bool silent = d.type == DialogType::DataInstall && param_word(ctx, kInstallMode) != kInstallShowsProgress;
    if (d.updates_left != 0 || silent) hide_dialog();
    else if (d.type != DialogType::Keyboard) show_dialog(d.screen);
}

/// Goes on to the next status when its time has come. Without guest threads time stands still.
void refresh_dialog(CpuContext* ctx) {
    Dialog& d = g_dialog;
    if (guest_runtime_active() && host_now_us() < d.ready_at) return;
    if (d.status == StatusShutdown) d.status = StatusNone;
    if (d.status != StatusInit) return;
    d.status = StatusRunning;
    d.buttons = get_ctrl_buttons();
    if (d.type == DialogType::Message) open_message(ctx);
    if (d.type == DialogType::Keyboard) open_keyboard(ctx);
}

/// Common checks of all calls but InitStart. Returns false when $v0 already has the error.
bool dialog_ready(CpuContext* ctx, DialogType type, std::optional<DialogStatus> needed) {
    if (g_dialog.type == type) {
        refresh_dialog(ctx);
        if (!needed || g_dialog.status == *needed) return true;
    }
    ctx->r[2] = g_dialog.type == type ? kErrInvalidStatus : kErrWrongType;
    return false;
}

/// No `sizes` means that it is not known which ones a PSP takes.
void dialog_init(CpuContext* ctx, DialogType type, std::initializer_list<uint32_t> sizes) {
    if (g_dialog.type != DialogType::None) refresh_dialog(ctx);
    if (g_dialog.status != StatusNone) { ctx->r[2] = kErrInvalidStatus; return; }
    const uint32_t param = ctx->r[4];
    const uint32_t size = param != 0 ? ctx->mem->read_u32(param) : 0u;
    if (param == 0 || (sizes.size() != 0 && std::find(sizes.begin(), sizes.end(), size) == sizes.end())) { ctx->r[2] = kErrInvalidSize; return; }
    Dialog& d = g_dialog = Dialog{};
    d.type = type;
    d.status = StatusInit;
    d.param = param;
    d.size = size;
    d.cross_confirms = d.screen.cross_confirms = param_word(ctx, 8) != 0;
    d.screen.language = param_word(ctx, 4);
    d.screen.hint = d.cross_confirms ? "X: confirm    O: cancel" : "O: confirm    X: cancel";
    if (type == DialogType::SaveData) {
        const auto unattended = g_confirm_deletes ? Unattended::ConfirmDeletes : Unattended::Confirm;
        d.savedata.emplace(ctx, param, has_display_window() ? Unattended::Wait : unattended);
    }
    const bool shows_something = type != DialogType::SaveData || d.savedata->visible();
    d.ready_at = host_now_us() + (shows_something ? 550'000u : 20'000u);
    ctx->r[2] = 0;
}

void dialog_update(CpuContext* ctx, DialogType type) {
    if (!dialog_ready(ctx, type, StatusRunning)) return;
    if (guest_runtime_active() && guest_wait_error() == 0) guest_delay_us(ctx, 50); // the dialog's threads work
    Dialog& d = g_dialog;
    if (d.type == type && d.status == StatusRunning) {
        ++d.updates;
        if (d.updates_left == 0) update_open_dialog(ctx);
        if (d.updates_left != 0 && --d.updates_left == 0) {
            ctx->mem->write_u32(d.param + kResultOffset, d.result);
            if (type == DialogType::Message) {
                ctx->mem->write_u32(d.param + kMessageResult, d.result);
                if (d.button && d.size >= kMessageSizeV2) ctx->mem->write_u32(d.param + kMessageButton, *d.button);
            }
            d.status = StatusFinished;
            hide_dialog();
        }
    }
    ctx->r[2] = 0;
}

void dialog_get_status(CpuContext* ctx, DialogType type) {
    if (dialog_ready(ctx, type, std::nullopt)) ctx->r[2] = g_dialog.status;
}

void end_shutdown(CpuContext* ctx) {
    if (g_dialog.status == StatusShutdown) g_dialog.status = StatusNone;
    exit_kernel_thread(ctx);
}

void dialog_shutdown(CpuContext* ctx, DialogType type) {
    if (!dialog_ready(ctx, type, StatusFinished)) return;
    g_dialog.status = StatusShutdown;
    g_dialog.ready_at = host_now_us() + 20'000u;
    // A kernel thread ends a dialog that shows nothing. That is over before the program goes on
    // when its thread is worse, otherwise once it waits for something.
    if (type == DialogType::SaveData && !g_dialog.savedata->visible() && guest_runtime_active()) {
        g_dialog.ready_at = UINT64_MAX;
        start_kernel_thread(ctx, "SceUtilityShutdown", &end_shutdown, 0u, 32);
    }
    ctx->r[2] = 0;
}

void dialog_abort(CpuContext* ctx, DialogType type) {
    if (!dialog_ready(ctx, type, StatusRunning)) return;
    if (g_dialog.updates_left == 0) {
        close_dialog(type == DialogType::DataInstall ? kCancelled : 0u); // not all files are there, and PPSSPP gives 1
        hide_dialog();
    }
    ctx->r[2] = 0;
}

void msg_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::Message, {0x23c, 0x244, 0x2c4}); }
void msg_update(CpuContext* ctx) { dialog_update(ctx, DialogType::Message); }
void msg_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::Message); }
void msg_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::Message); }
void msg_abort(CpuContext* ctx) { dialog_abort(ctx, DialogType::Message); }
void osk_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::Keyboard, {0x40, 0x44}); }
void osk_update(CpuContext* ctx) { dialog_update(ctx, DialogType::Keyboard); }
void osk_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::Keyboard); }
void osk_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::Keyboard); }
void savedata_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::SaveData, {0x5c8, 0x5dc, 0x600}); }
void savedata_update(CpuContext* ctx) { dialog_update(ctx, DialogType::SaveData); }
void savedata_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::SaveData); }
void savedata_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::SaveData); }
void netconf_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::Network, {0x38, 0x40, 0x44}); }
void netconf_update(CpuContext* ctx) { dialog_update(ctx, DialogType::Network); }
void netconf_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::Network); }
void netconf_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::Network); }
void gamesharing_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::GameSharing, {0x50, 0x54, 0x64}); }
void gamesharing_update(CpuContext* ctx) { dialog_update(ctx, DialogType::GameSharing); }
void gamesharing_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::GameSharing); }
void gamesharing_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::GameSharing); }
void screenshot_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::Screenshot, {0x1b4, 0x3a0, 0x3a4}); }
void screenshot_update(CpuContext* ctx) {
    if (g_dialog.type == DialogType::Screenshot && g_dialog.status == StatusWaiting) ctx->r[2] = 0; // nothing to do
    else dialog_update(ctx, DialogType::Screenshot);
}
/// Ends the waiting of the mode for several pictures, as JPCSP and PPSSPP have it from a trace of a PSP.
void screenshot_contstart(CpuContext* ctx) {
    if (!dialog_ready(ctx, DialogType::Screenshot, StatusWaiting)) return;
    g_dialog.status = StatusFinished;
    ctx->mem->write_u32(g_dialog.param + kResultOffset, 0u);
    ctx->r[2] = 0;
}
void screenshot_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::Screenshot); }
void screenshot_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::Screenshot); }
void datainstall_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::DataInstall, {0x590, 0x598}); }
void datainstall_update(CpuContext* ctx) { dialog_update(ctx, DialogType::DataInstall); }
void datainstall_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::DataInstall); }
void datainstall_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::DataInstall); }
void datainstall_abort(CpuContext* ctx) { dialog_abort(ctx, DialogType::DataInstall); }
void install_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::Install, {}); }
void install_update(CpuContext* ctx) { dialog_update(ctx, DialogType::Install); }
void install_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::Install); }
void install_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::Install); }
void signin_initstart(CpuContext* ctx) { dialog_init(ctx, DialogType::Signin, {0x40}); }
void signin_update(CpuContext* ctx) { dialog_update(ctx, DialogType::Signin); }
void signin_getstatus(CpuContext* ctx) { dialog_get_status(ctx, DialogType::Signin); }
void signin_shutdownstart(CpuContext* ctx) { dialog_shutdown(ctx, DialogType::Signin); }

// The browser is not available. A PSP gives the same error to a program that leaves it too
// little memory, so programs expect it; the browser never becomes the current dialog.
void html_initstart(CpuContext* ctx) {
    const uint32_t size = ctx->r[4] != 0 ? ctx->mem->read_u32(ctx->r[4]) : 0u;
    const bool known = size == 0x70 || size == 0x78 || size == 0x80 || size == 0x98 || size == 0xa4 || size == 0xa8;
    ctx->r[2] = known ? kErrNoBrowserMemory : kErrInvalidSize;
}
void html_not_running(CpuContext* ctx) { ctx->r[2] = kErrWrongType; }

// Settings for a connection: number 1 is the computer's, when the user allows it.
constexpr uint32_t kErrNoNetworkSettings = 0x80110601u;
void sceUtilityCheckNetParam(CpuContext* ctx) {
    const auto number = static_cast<int32_t>(ctx->r[4]);
    ctx->r[2] = number == 0 || inet::profile_exists(number) ? 0u : kErrNoNetworkSettings;
}
/// The names of the settings and of the access point; everything else is 0: no key, an automatic
/// address, no proxy.
void sceUtilityGetNetParam(CpuContext* ctx) {
    const uint32_t code = ctx->r[5], to = ctx->r[6];
    sceUtilityCheckNetParam(ctx);
    if (ctx->r[2] != 0 || ctx->r[4] == 0 || to == 0) return;
    if (code <= 1u) ctx->mem->write_block(to, "AnyPSP", 7);
    else ctx->mem->write_u32(to, 0);
}
/// The settings that were used last: a PSP offers them first.
void sceUtilityGetNetParamLatestID(CpuContext* ctx) {
    if (ctx->r[4] != 0) ctx->mem->write_u32(ctx->r[4], inet::profile_exists(1) ? 1u : 0u);
    ctx->r[2] = 0;
}

// Shared stubs for the remaining niche utility dialogs (Netplay, Auth,
// AutoConnect, DNAS, PS3Scan, Psn, RssReader/RssSubscriber,
// SavedataErr, StoreCheckout).
// Verdict: these are documented safe stubs, not real
// implementations - they return OK (Init/Update/Shutdown) or FINISHED
// (GetStatus) without maintaining per-dialog state.
void util_ok(CpuContext* ctx) { ctx->r[2] = 0; }
void util_finished(CpuContext* ctx) { ctx->r[2] = 3; }

} // namespace

void set_osk_text(const std::string& text) { g_osk_text = text; }
void set_confirm_deletes(bool confirm) { g_confirm_deletes = confirm; }

uint32_t system_date_format() { return system_param(4); }
uint32_t system_setting(uint32_t id) { return system_param(id); }
bool system_clock_has_12_hours() { return system_param(5) != 0; }

std::string system_nickname() {
    const auto& chosen = menu_settings().nickname;
    return chosen && !chosen->empty() ? *chosen : "AnyPSP";
}

void set_system_settings_folder(const std::string& folder) {
    g_settings_folder = folder;
    g_menu_settings.reset();
}

std::filesystem::path system_settings_folder() {
    return g_settings_folder.empty() ? vfs_system_folder() / "flash1" / "registry"
                                     : std::filesystem::path(g_settings_folder);
}

std::optional<int32_t> chosen_time_zone() {
    constexpr int32_t kDay = 24 * 60, kSummerTime = 60;
    const auto& chosen = menu_settings();
    if (!chosen.time_zone) return std::nullopt;
    const auto zone = static_cast<int32_t>(*chosen.time_zone);
    if (zone <= -kDay || zone >= kDay) return std::nullopt;
    return zone + (chosen.summer_time.value_or(0) != 0 ? kSummerTime : 0);
}

void register_sce_utility(nid::NidRegistry& reg) {
    reg.register_by_name("sceUtility", "sceUtilityGetSystemParamInt", &sceUtilityGetSystemParamInt, true);
    reg.register_by_name("sceUtility", "sceUtilityGetSystemParamString", &sceUtilityGetSystemParamString, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadModule", &sceUtilityLoadModule, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadModule", &sceUtilityUnloadModule, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadNetModule", &sceUtilityLoadNetModule, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadNetModule", &sceUtilityUnloadNetModule, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadAvModule", &sceUtilityLoadAvModule, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadAvModule", &sceUtilityUnloadAvModule, true);
    reg.register_by_name("sceUtility", "sceUtilityLoadUsbModule", &sceUtilityLoadUsbModule, true);
    reg.register_by_name("sceUtility", "sceUtilityUnloadUsbModule", &sceUtilityUnloadUsbModule, true);
    reg.register_by_name("sceUtility", "sceUtilitySetSystemParamInt", &sceUtilitySetSystemParamInt, true);
    reg.register_by_name("sceUtility", "sceUtilitySetSystemParamString", &sceUtilitySetSystemParamString, true);
    reg.register_by_name("sceUtility", "sceUtilityCheckNetParam", &sceUtilityCheckNetParam, true);
    reg.register_by_name("sceUtility", "sceUtilityGetNetParam", &sceUtilityGetNetParam, true);
    reg.register_handler("sceUtility", 0xECE1D3E5u, "sceUtility_ECE1D3E5", &set_auth_name, true);
    reg.register_handler("sceUtility", 0x28D35634u, "sceUtility_28D35634", &get_auth_name, true);
    reg.register_handler("sceUtility", 0x70267ADFu, "sceUtility_70267ADF", &set_auth_key, true);
    reg.register_handler("sceUtility", 0xEF3582B2u, "sceUtility_EF3582B2", &get_auth_key, true);
    // The one for the PSP's menu. Its dialog for connections expects the same of it.
    reg.register_handler("sceUtility_netparam_internal", 0x67C2105Bu, "sceUtilityGetNetParamInt", &sceUtilityGetNetParam, true);
    // There is only one to remember, and no power switch to lock while a dialog is open.
    reg.register_handler("sceUtility_netparam_internal", 0x6D77B975u, "sceUtilitySetNetParamLatestID", &sceUtilityCheckNetParam, true);
    reg.register_handler("sceUtility_private", 0x031D0944u, "sceUtilityDialogPowerLock", &util_ok, true);
    reg.register_handler("sceUtility_private", 0xB9D9C78Fu, "sceUtilityDialogPowerUnlock", &util_ok, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogInitStart", &msg_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogUpdate", &msg_update, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogGetStatus", &msg_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogShutdownStart", &msg_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityMsgDialogAbort", &msg_abort, true);
    reg.register_by_name("sceUtility", "sceUtilityOskInitStart", &osk_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityOskUpdate", &osk_update, true);
    reg.register_by_name("sceUtility", "sceUtilityOskGetStatus", &osk_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityOskShutdownStart", &osk_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataInitStart", &savedata_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataUpdate", &savedata_update, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataGetStatus", &savedata_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilitySavedataShutdownStart", &savedata_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfInitStart", &netconf_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfShutdownStart", &netconf_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfUpdate", &netconf_update, true);
    reg.register_by_name("sceUtility", "sceUtilityNetconfGetStatus", &netconf_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerInitStart", &html_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerUpdate", &html_not_running, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerGetStatus", &html_not_running, true);
    reg.register_by_name("sceUtility", "sceUtilityHtmlViewerShutdownStart", &html_not_running, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingInitStart", &gamesharing_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingUpdate", &gamesharing_update, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingGetStatus", &gamesharing_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityGameSharingShutdownStart", &gamesharing_shutdownstart, true);
    // Additional headless utility dialogs (documented safe stubs; see util_ok).
    reg.register_by_name("sceUtility", "sceNetplayDialogInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceNetplayDialogUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceNetplayDialogGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceNetplayDialogShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityAuthDialogShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityAutoConnectAbort", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityDNASShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallInitStart", &datainstall_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallUpdate", &datainstall_update, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallGetStatus", &datainstall_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallShutdownStart", &datainstall_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityGamedataInstallAbort", &datainstall_abort, true);
    reg.register_by_name("sceUtility", "sceUtilityGetNetParamLatestID", &sceUtilityGetNetParamLatestID, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallInitStart", &install_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallUpdate", &install_update, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallGetStatus", &install_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityInstallShutdownStart", &install_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninInitStart", &signin_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninUpdate", &signin_update, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninGetStatus", &signin_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityNpSigninShutdownStart", &signin_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityPS3ScanShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityPsnShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderContStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityRssReaderShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityRssSubscriberShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilitySavedataErrShutdownStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotInitStart", &screenshot_initstart, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotContStart", &screenshot_contstart, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotUpdate", &screenshot_update, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotGetStatus", &screenshot_getstatus, true);
    reg.register_by_name("sceUtility", "sceUtilityScreenshotShutdownStart", &screenshot_shutdownstart, true);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutInitStart", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutUpdate", &util_ok, false);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutGetStatus", &util_finished, false);
    reg.register_by_name("sceUtility", "sceUtilityStoreCheckoutShutdownStart", &util_ok, false);
}

} // namespace anypsp::prx

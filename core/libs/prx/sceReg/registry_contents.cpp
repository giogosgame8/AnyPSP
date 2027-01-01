#include "libs/prx/sceReg/registry_contents.hpp"

#include "libs/prx/sceFont/font_styles.hpp"
#include "libs/prx/sceUtility/sce_utility.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <string_view>

namespace anypsp::prx {
namespace {

/// The folders of a PSP with firmware 6.6x, each with its entries in their order: `name=` a number or a text, `name:` the size of
/// data (and the data after a comma, if it is text), `name/` a folder. Names, types and sizes are what pspautotests misc/reg read on a PSP, as
/// published in PPSSPP (Core/HLE/sceReg.cpp, GPL 2 or later). What belongs to one owner only is empty here.
constexpr char kContents[] =
    "/REGISTRY category_version=102\n"
    "/CONFIG VIDEO/ PHOTO/ MUSIC/ BROWSER/ BROWSER2/ LFTV/ RSS/ ALARM/ PREMO/ CAMERA/ DISPLAY/ NP/ ONESEG/ SYSTEM/ DATE/ "
    "NETWORK/ OSK/ INFOBOARD/ BT/ GAME/\n"
    "/CONFIG/VIDEO menu_language:2,en sound_language:2,00 subtitle_language:2,en appended_volume=0 lr_button_enable=1 "
    "list_play_mode=1 title_display_mode=0 output_ext_menu=0 output_ext_func=0\n"
    "/CONFIG/PHOTO slideshow_speed=1\n"
    "/CONFIG/MUSIC wma_play=0 visualizer_mode=0 track_info_mode=1\n"
    "/CONFIG/BROWSER home_uri=\"\" cookie_mode=1 proxy_mode=2 proxy_address=\"\" proxy_port=0 picture=1 animation=1 "
    "javascript=1 cache_size=512 char_size=1 disp_mode=0 connect_mode=0 flash_activated=0 flash_play=0 proxy_protect=0 "
    "proxy_autoauth=0 proxy_user=\"\" proxy_password=\"\" webpage_quality=0\n"
    "/CONFIG/BROWSER2 tm_service=0 tm_ec_ttl=0 tm_ec_ttl_update_time:8 tm_service_sub_status=0\n"
    "/CONFIG/LFTV easy_reg_done=0 netav_domain_name=\"\" netav_ip_address=\"172.29.71.1\" netav_port_no_home=5021 "
    "netav_port_no_away=5021 netav_nonce=\"\" base_station_version=\"0.000\" base_station_region=0 tuner_type=0 "
    "input_line=0 tv_channel=0 bitrate_home=0 bitrate_away=0 channel_setting_jp:24 channel_setting_us:68 "
    "channel_setting_us_catv:125 overwrite_netav_setting=1 screen_mode=0 remocon_setting_region=0 remocon_setting:96 "
    "remocon_setting_revision=\"0000.00\" external_tuner_channel=0 ssid=\"\" audio_gain=0 broadcast_standard_video1=0 "
    "broadcast_standard_video2=0 version=0 tv_channel_range=0 tuner_type_no=0 input_line_no=0 audio_channel=0 "
    "shared_remocon_setting:96\n"
    "/CONFIG/RSS download_items=5\n"
    "/CONFIG/ALARM alarm_0_time=-1 alarm_1_time=-1 alarm_2_time=-1 alarm_3_time=-1 alarm_4_time=-1 alarm_5_time=-1 "
    "alarm_6_time=-1 alarm_7_time=-1 alarm_8_time=-1 alarm_9_time=-1 alarm_0_property=0 alarm_1_property=0 "
    "alarm_2_property=0 alarm_3_property=0 alarm_4_property=0 alarm_5_property=0 alarm_6_property=0 alarm_7_property=0 "
    "alarm_8_property=0 alarm_9_property=0\n"
    "/CONFIG/PREMO guide_page=1 response=0 ps3_name=\"\" ps3_mac:6 ps3_keytype=0 ps3_key:16 custom_video_bitrate1=0 "
    "custom_video_bitrate2=0 custom_video_buffer1=0 custom_video_buffer2=0 setting_internet=0 button_assign=0 flags=0 "
    "account_id:16 login_id=\"\" password=\"\"\n"
    "/CONFIG/CAMERA still_size=1 movie_size=1 still_quality=0 movie_quality=0 movie_fps=1 white_balance=0 exposure_bias=0 "
    "shutter_sound_mode=0 file_folder=101 file_number=1 msid:16 still_effect=0 medium_type=0 file_number_eflash=1 "
    "folder_number_eflash=101\n"
    "/CONFIG/DISPLAY aspect_ratio=0 scan_mode=0 screensaver_start_time=600 color_space_mode=0 pi_blending_mode=1\n"
    "/CONFIG/NP env=\"np\" account_id:16 login_id=\"\" password=\"\" auto_sign_in_enable=0 nav_only=0 np_ad_clock_diff=0 "
    "view_mode=0 np_geo_filtering=0 guest_country=\"\" guest_lang=\"\" guest_yob=0 guest_mob=0 guest_dob=0 check_drm=0\n"
    "/CONFIG/ONESEG schedule_data_key:16\n"
    "/CONFIG/SYSTEM owner_name=\"\" backlight_brightness=3 umd_autoboot=1 usb_charge=1 umd_cache=1 usb_auto_connect=1 "
    "slide_action=0 first_boot_tick:64 owner_mob=0 owner_dob=0 slide_welcome=0 exh_mode=0 XMB/ SOUND/ POWER_SAVING/ LOCK/ "
    "CHARACTER_SET/\n"
    "/CONFIG/SYSTEM/XMB theme_type=0 language=1 button_assign=1 THEME/\n"
    "/CONFIG/SYSTEM/XMB/THEME color_mode=0 wallpaper_mode=0 system_color=0 custom_theme_mode=0\n"
    "/CONFIG/SYSTEM/SOUND main_volume=27 mute=0 avls=0 equalizer_mode=0 operation_sound_mode=1 dynamic_normalizer=0\n"
    "/CONFIG/SYSTEM/POWER_SAVING suspend_interval=600 backlight_off_interval=300 wlan_mode=0 active_backlight_mode=0\n"
    "/CONFIG/SYSTEM/LOCK password:4,0000 parental_level=0 browser_start=0\n"
    "/CONFIG/SYSTEM/CHARACTER_SET oem=5 ansi=19\n"
    "/CONFIG/DATE time_format=0 date_format=2 summer_time=0 time_zone_offset=60 time_zone_area=\"\"\n"
    "/CONFIG/NETWORK ADHOC/ INFRASTRUCTURE/ GO_MESSENGER/\n"
    "/CONFIG/NETWORK/ADHOC channel=0 ssid_prefix=\"PSP\"\n"
    "/CONFIG/NETWORK/INFRASTRUCTURE latest_id=0 eap_md5=0 auto_setting=2 wifisvc_setting=0 btdun_warnings_check=0 0/\n"
    "/CONFIG/NETWORK/INFRASTRUCTURE/0 SUB1/ version=5 device=1 cnf_name=\"\" ssid=\"\" auth_proto=0 wep_key:5 "
    "how_to_set_ip=0 ip_address=\"\" netmask=\"\" default_route=\"\" dns_flag=0 primary_dns=\"\" secondary_dns=\"\" "
    "auth_name=\"\" auth_key=\"\" http_proxy_flag=0 http_proxy_server=\"\" http_proxy_port=8080 auth_8021x_type=0 "
    "auth_8021x_auth_name=\"\" auth_8021x_auth_key=\"\" wpa_key_type=0 wpa_key:64 browser_flag=0 wifisvc_config=0\n"
    "/CONFIG/NETWORK/INFRASTRUCTURE/0/SUB1 wifisvc_auth_name=\"\" wifisvc_auth_key=\"\" wifisvc_option=0 "
    "last_leased_dhcp_addr=\"\" bt_id=0 at_command=\"\" phone_number=\"\"\n"
    "/CONFIG/NETWORK/GO_MESSENGER auth_name=\"\" auth_key=\"\"\n"
    "/CONFIG/OSK version_id=550 disp_locale=1 writing_locale=1 input_char_mask=15 keytop_index=5\n"
    "/CONFIG/INFOBOARD locale_lang=\"\" qa_server=0\n"
    "/CONFIG/BT connect_mode=0 DEVICE0/ DEVICE1/ DEVICE2/ DEVICE3/ DEVICE4/ DEVICE5/ DEVICE6/ DEVICE7/\n"
    "/CONFIG/BT/DEVICE0 audio_type=1 device_type=0 device_name:64\n"
    "/CONFIG/GAME hibernation_ow_guide=1 hibernation_op_guide=1 subs_expiration_guide=1\n"
    "/DATA FONT/ COUNT/\n"
    "/DATA/FONT path_name=\"flash0:/font\" num_fonts=18 PROPERTY/\n"
    "/DATA/FONT/PROPERTY\n"
    "/DATA/COUNT boot_count=0 game_exec_count=0 slide_count=0 usb_connect_count=0 wifi_connect_count=0 psn_access_count=0\n"
    "/SYSPROFILE sound_reduction=0 RESOLUTION/\n"
    "/SYSPROFILE/RESOLUTION horizontal=8210 vertical=8210\n";

GuestRegistry::Key number(uint32_t value) {
    return {0, GuestRegistry::kNumber,
            {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)}};
}
GuestRegistry::Key text(std::string_view value) {
    GuestRegistry::Key key{0, GuestRegistry::kText, {value.begin(), value.end()}};
    key.bytes.push_back(0);
    return key;
}

} // namespace

GuestRegistry::Tree registry_contents() {
    GuestRegistry::Tree tree;
    std::istringstream lines(kContents);
    for (std::string line; std::getline(lines, line);) {
        std::istringstream words(line);
        std::string path;
        words >> path;
        auto& entries = tree[path];
        for (std::string word; words >> word;) {
            const size_t end = word.find_first_of("=:/");
            const std::string name = word.substr(0, end), value = word.substr(end + 1);
            GuestRegistry::Key key{0, GuestRegistry::kFolder, {}};
            if (word[end] == ':') {
                char* rest = nullptr;
                key = {0, GuestRegistry::kData, std::vector<uint8_t>(std::strtoul(value.c_str(), &rest, 10))};
                if (*rest == ',') std::copy_n(rest + 1, key.bytes.size(), key.bytes.begin());
            } else if (word[end] == '=') {
                key = value[0] == '"' ? text(std::string_view(value).substr(1, value.size() - 2))
                                      : number(static_cast<uint32_t>(std::strtol(value.c_str(), nullptr, 10)));
            }
            GuestRegistry::set(entries, name, std::move(key));
        }
    }
    for (int device = 1; device < 8; ++device) tree["/CONFIG/BT/DEVICE" + std::to_string(device)] = tree["/CONFIG/BT/DEVICE0"];

    // What the settings of this console say.
    const auto setting = [&](const char* path, const char* name, uint32_t id) {
        GuestRegistry::set(tree[path], name, number(system_setting(id)));
    };
    GuestRegistry::set(tree["/CONFIG/SYSTEM"], "owner_name", text(system_nickname()));
    setting("/CONFIG/NETWORK/ADHOC", "channel", 2);
    setting("/CONFIG/SYSTEM/POWER_SAVING", "wlan_mode", 3);
    setting("/CONFIG/DATE", "date_format", 4);
    setting("/CONFIG/DATE", "time_format", 5);
    setting("/CONFIG/DATE", "time_zone_offset", 6);
    setting("/CONFIG/DATE", "summer_time", 7);
    setting("/CONFIG/SYSTEM/XMB", "language", 8);
    setting("/CONFIG/SYSTEM/XMB", "button_assign", 9);

    size_t index = 0;
    for (const auto& font : system_fonts()) {
        const std::string name = "INFO" + std::to_string(index++);
        GuestRegistry::set(tree["/DATA/FONT/PROPERTY"], name, {0, GuestRegistry::kFolder, {}});
        auto& entries = tree["/DATA/FONT/PROPERTY/" + name];
        const auto& style = font.style;
        const auto steps = [](float value) { return number(static_cast<uint32_t>(value * 64.0f)); };
        const std::pair<const char*, GuestRegistry::Key> values[] = {
            {"h_size", steps(style.h)}, {"v_size", steps(style.v)}, {"h_resolution", steps(style.h_res)},
            {"v_resolution", steps(style.v_res)}, {"extra_attributes", number(style.attributes)}, {"weight", steps(style.weight)},
            {"family_code", number(style.family)}, {"style", number(style.style)}, {"sub_style", number(style.style_sub)},
            {"language_code", number(style.language)}, {"region_code", number(style.region)}, {"country_code", number(style.country)},
            {"font_name", text(style.name)}, {"file_name", text(style.file)}, {"expire_date", number(style.expire)},
            {"shadow_option", number(0)}};
        for (const auto& [key, value] : values) GuestRegistry::set(entries, key, value);
    }
    return tree;
}

} // namespace anypsp::prx

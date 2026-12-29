#include "unit/test_framework.hpp"

#include <exception>
#include <iostream>

void run_nid_and_loader_tests();
void run_mips_decoder_tests();
void run_vfpu_tests();
void run_runtime_and_gpu_tests();
void run_music_common_tests();
void run_sce_mp3_tests();
void run_font_tests();
void run_small_library_tests();
void run_menu_tests();
void run_home_network_tests();
void run_local_network_tests();
void run_cheat_tests();
void run_http_tests();
void run_inet_stack_tests();
void run_media_tests();
void run_program_file_tests();
void run_sound_decoder_tests();
void run_sce_io_tests();
void run_hash_utility_tests();
void run_random_utility_tests();
void run_rtc_format_tests();
void run_driver_export_tests();
void run_firmware_export_tests();
void run_deflt_tests();
void run_threadman_and_utility_tests();
void run_utility_dialog_tests();
void run_guest_runtime_tests();
void run_paf_library_tests();
void run_ge_tests();
void run_host_settings_tests();
void run_launcher_tests();

static void run_all() {
    run_nid_and_loader_tests();
    run_mips_decoder_tests();
    run_vfpu_tests();
    run_runtime_and_gpu_tests();
    run_music_common_tests();
    run_sce_mp3_tests();
    run_font_tests();
    run_small_library_tests();
    run_home_network_tests();
    run_local_network_tests();
    run_cheat_tests();
    run_http_tests();
    run_inet_stack_tests();
    run_media_tests();
    run_program_file_tests();
    run_sound_decoder_tests();
    run_sce_io_tests();
    run_hash_utility_tests();
    run_random_utility_tests();
    run_rtc_format_tests();
    run_deflt_tests();
    run_driver_export_tests();
    run_firmware_export_tests();
    run_threadman_and_utility_tests();
    run_utility_dialog_tests();
    run_guest_runtime_tests();
    run_paf_library_tests();
    run_ge_tests();
    run_host_settings_tests();
    run_launcher_tests();
    run_menu_tests(); // last: from then on, this program was started by another one
}

int main() {
    try {
        run_all();
    } catch (const std::exception& ex) {
        std::cerr << "[FAIL] stopped by an exception: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "Unit tests finished: " << anypsp_test::g_checks << " checks, "
              << anypsp_test::g_failures << " failures.\n";
    return (anypsp_test::g_failures == 0) ? 0 : 1;
}

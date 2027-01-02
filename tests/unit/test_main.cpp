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

static const char* g_group = ""; // that runs now
#define RUN(group) (g_group = #group, group())

static void run_all() {
    RUN(run_nid_and_loader_tests);
    RUN(run_mips_decoder_tests);
    RUN(run_vfpu_tests);
    RUN(run_runtime_and_gpu_tests);
    RUN(run_music_common_tests);
    RUN(run_sce_mp3_tests);
    RUN(run_font_tests);
    RUN(run_small_library_tests);
    RUN(run_home_network_tests);
    RUN(run_local_network_tests);
    RUN(run_cheat_tests);
    RUN(run_http_tests);
    RUN(run_inet_stack_tests);
    RUN(run_media_tests);
    RUN(run_program_file_tests);
    RUN(run_sound_decoder_tests);
    RUN(run_sce_io_tests);
    RUN(run_hash_utility_tests);
    RUN(run_random_utility_tests);
    RUN(run_rtc_format_tests);
    RUN(run_deflt_tests);
    RUN(run_driver_export_tests);
    RUN(run_firmware_export_tests);
    RUN(run_threadman_and_utility_tests);
    RUN(run_utility_dialog_tests);
    RUN(run_guest_runtime_tests);
    RUN(run_paf_library_tests);
    RUN(run_ge_tests);
    RUN(run_host_settings_tests);
    RUN(run_launcher_tests);
    RUN(run_menu_tests); // last: from then on, this program was started by another one
}

int main() {
    try {
        run_all();
    } catch (const std::exception& ex) {
        std::cerr << "[FAIL] " << g_group << " stopped by an exception: " << ex.what() << "\n";
        return 1;
    }
    std::cout << "Unit tests finished: " << anypsp_test::g_checks << " checks, "
              << anypsp_test::g_failures << " failures.\n";
    return (anypsp_test::g_failures == 0) ? 0 : 1;
}

cmake_minimum_required(VERSION 3.22)
project(AnyPSP VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ANYPSP_BUILD_TESTS "Build AnyPSP unit and integration tests" ON)
option(ANYPSP_BUILD_NID_AUDIT "Build the runtime NID registry inspection tool" OFF)

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /EHsc /MP)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(WIN32) # MinGW
        add_link_options(-static) # the programs need no other files
        add_compile_options(-Wno-unknown-pragmas)
        add_compile_definitions(_WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A000006 NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
endif()

# Core libraries
add_library(anypsp_zlib_inflate STATIC
    third_party/zlib/adler32.c
    third_party/zlib/crc32.c
    third_party/zlib/inffast.c
    third_party/zlib/inflate.c
    third_party/zlib/inftrees.c
    third_party/zlib/zutil.c
)
target_include_directories(anypsp_zlib_inflate SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib)
target_compile_definitions(anypsp_zlib_inflate PUBLIC Z_PREFIX)

add_library(anypsp_at3 STATIC
    third_party/at3_standalone/atrac.cpp
    third_party/at3_standalone/atrac3.cpp
    third_party/at3_standalone/atrac3plus.cpp
    third_party/at3_standalone/atrac3plusdec.cpp
    third_party/at3_standalone/atrac3plusdsp.cpp
    third_party/at3_standalone/fft.cpp
    third_party/at3_standalone/get_bits.cpp
    third_party/at3_standalone/mem.cpp
    third_party/at3_standalone/shim/log.cpp
)
target_include_directories(anypsp_at3 SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/at3_standalone)
target_include_directories(anypsp_at3 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/at3_standalone/shim)
target_compile_options(anypsp_at3 PRIVATE $<IF:$<CXX_COMPILER_ID:MSVC>,/w,-w>) # not our code

add_subdirectory(third_party/ffmpeg)

add_library(anypsp_media STATIC
    core/font/outline_font.cpp
    core/font/pgf_font.cpp
    core/media/decoders.cpp
    core/media/resource_file.cpp
    core/media/avc_timing.cpp
    core/media/mp4_file.cpp
    core/media/mpeg_stream.cpp
)
target_include_directories(anypsp_media PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(anypsp_media PRIVATE anypsp_ffmpeg)

add_library(anypsp_nid STATIC
    core/libs/nid/sha1.cpp
    core/libs/nid/nid_registry.cpp
    core/libs/nid/call_trace.cpp
)
if(MSVC)
    # One small function for each function of the PSP that can be logged.
    set_source_files_properties(core/libs/nid/call_trace.cpp PROPERTIES COMPILE_OPTIONS "/bigobj")
endif()
target_include_directories(anypsp_nid PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)

add_library(anypsp_loader STATIC
    core/loader/disc_image.cpp
    core/loader/elf_loader.cpp
    core/loader/packed_relocations.cpp
    core/loader/param_sfo.cpp
    core/loader/start_list.cpp
    core/loader/system_settings.cpp
    core/loader/program_file.cpp
)
target_include_directories(anypsp_loader PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(anypsp_loader PUBLIC anypsp_nid PRIVATE anypsp_zlib_inflate)

add_library(anypsp_mips STATIC
    core/mips/decoder.cpp
)
target_include_directories(anypsp_mips PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)

add_library(anypsp_gpu STATIC
    core/gpu/ge_parser.cpp
    core/gpu/ge_timing.cpp
    core/gpu/ge_backend.cpp
    core/gpu/pixel_pipeline.cpp
    core/gpu/software_rasterizer.cpp
    core/gpu/worker_pool.cpp
    core/gpu/d3d11_drawer.cpp
    core/gpu/texture_check.cpp
    core/gpu/texture_files.cpp
)
target_include_directories(anypsp_gpu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
if(WIN32)
    target_link_libraries(anypsp_gpu PUBLIC d3d11 d3dcompiler ole32 windowscodecs)
endif()
find_package(Threads REQUIRED)
target_link_libraries(anypsp_gpu PUBLIC Threads::Threads)

add_library(anypsp_runtime STATIC
    core/audio/music_visualizer.cpp
    core/runtime/guest_memory.cpp
    core/runtime/code_recorder.cpp
    core/runtime/cpu_context.cpp
    core/runtime/dispatch.cpp
    core/runtime/diagnostics.cpp
    core/runtime/fpu.cpp
    core/runtime/interpreter.cpp
    core/runtime/run_report.cpp
    core/runtime/vfpu.cpp
    core/runtime/fiber.cpp
    core/runtime/guest_stacks.cpp
    core/runtime/dualsense.cpp
    core/runtime/home_network.cpp
    core/runtime/host_gamepad.cpp
    core/runtime/cheats.cpp
    core/runtime/host_internet.cpp
    core/runtime/host_settings.cpp
    core/runtime/host_sleep.cpp
    core/runtime/local_network.cpp
    core/runtime/scheduler.cpp
    core/runtime/secure_client.cpp
    core/runtime/win32_window.cpp
)
target_include_directories(anypsp_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(anypsp_runtime PUBLIC anypsp_mips anypsp_nid anypsp_gpu)
if(WIN32)
    target_link_libraries(anypsp_runtime PUBLIC ws2_32 iphlpapi secur32) # local_network.cpp, host_internet.cpp, secure_client.cpp
endif()

add_library(anypsp_prx STATIC
    core/libs/prx/prx_registry.cpp
    core/libs/prx/sceKernel/kernel_heap.cpp
    core/libs/prx/sceKernel/load_exec.cpp
    core/libs/prx/sceKernel/module_manager.cpp
    core/libs/prx/sceVshDrivers/menu_drivers.cpp
    core/libs/prx/sceKernel/sysmem.cpp
    core/libs/prx/sceCcc/sce_ccc.cpp
    core/libs/prx/sceCustomFirmware/sce_custom_firmware.cpp
    core/libs/prx/sceDriverState/sce_driver_state.cpp
    core/libs/prx/sceGu/sce_gu.cpp
    core/libs/prx/scePafStdio/sce_paf_stdio.cpp
    core/libs/prx/sceFirmwareNids/sce_extra_exports.cpp
    core/libs/prx/sceFirmwareNids/sce_firmware_nids.cpp
    core/libs/prx/sceKernel/sce_kernel.cpp
    core/libs/prx/sceIo/sce_io.cpp
    core/libs/prx/sceIo/added_drives.cpp
    core/libs/prx/sceDisplay/sce_display.cpp
    core/libs/prx/sceGe/sce_ge.cpp
    core/libs/prx/sceCtrl/sce_ctrl.cpp
    core/libs/prx/sceAudio/audio_mixer.cpp
    core/libs/prx/sceAudio/host_audio.cpp
    core/libs/prx/sceAudio/sce_audio.cpp
    core/libs/prx/sceRtc/sce_rtc.cpp
    core/libs/prx/scePower/sce_power.cpp
    core/libs/prx/sceUmd/sce_umd.cpp
    core/libs/prx/sceUsb/sce_usb.cpp
    core/libs/prx/sceUsbCam/sce_usb_cam.cpp
    core/libs/prx/sceUsbGps/sce_usb_gps.cpp
    core/libs/prx/sceSysEvent/sce_sys_event.cpp
    core/libs/prx/sceHttpStorage/sce_http_storage.cpp
    core/libs/prx/sceNetLib/sce_net_lib.cpp
    core/libs/prx/sceUtility/dialog_screen.cpp
    core/libs/prx/sceUtility/keyboard_screen.cpp
    core/libs/prx/sceUtility/original_dialog.cpp
    core/libs/prx/sceUtility/original_keyboard.cpp
    core/libs/prx/sceUtility/original_screen.cpp
    core/libs/prx/sceUtility/on_screen_keyboard.cpp
    core/libs/prx/sceUtility/savedata.cpp
    core/libs/prx/sceUtility/sce_utility.cpp
    core/libs/prx/sceNet/sce_net.cpp
    core/libs/prx/sceNetAdhoc/adhoc_control.cpp
    core/libs/prx/sceNetAdhoc/adhoc_game_data.cpp
    core/libs/prx/sceNetAdhoc/adhoc_matching.cpp
    core/libs/prx/sceNetAdhoc/adhoc_network.cpp
    core/libs/prx/sceNetAdhoc/adhoc_sockets.cpp
    core/libs/prx/sceNetInet/apctl.cpp
    core/libs/prx/sceNetInet/inet_stack.cpp
    core/libs/prx/sceNetInet/resolver.cpp
    core/libs/prx/sceNetInet/sce_net_inet.cpp
    core/libs/prx/sceReg/sce_reg.cpp
    core/libs/prx/sceReg/registry_contents.cpp
    core/libs/prx/sceSasCore/sce_sas.cpp
    core/libs/prx/sceFont/font_styles.cpp
    core/libs/prx/sceFont/sce_font.cpp
    core/libs/prx/sceHeap/sce_heap.cpp
    core/libs/prx/sceAtrac/atrac_codec.cpp
    core/libs/prx/sceAtrac/sce_atrac.cpp
    core/libs/prx/sceAudiocodec/sce_audiocodec.cpp
    core/libs/prx/sceSasCore/sas_reverb.cpp
    core/libs/prx/sceMp3/sce_mp3.cpp
    core/libs/prx/sceMp3/minimp3_impl.cpp
    core/libs/prx/sceDmac/sce_dmac.cpp
    core/libs/prx/StdioForUser/stdio_for_user.cpp
    core/libs/prx/KernelLibrary/kernel_library.cpp
    core/libs/prx/scePeripheral/sce_peripheral.cpp
    core/libs/prx/sceHttp/http_cookies.cpp
    core/libs/prx/sceHttp/http_text.cpp
    core/libs/prx/sceHttp/sce_http.cpp
    core/libs/prx/sceExtra/sce_extra.cpp
    core/libs/prx/sceExtended/sce_extended.cpp
    core/libs/prx/sceMedia/sce_media.cpp
    core/libs/prx/sceAac/sce_aac.cpp
    core/libs/prx/sceMp4/sce_mp4.cpp
    core/libs/prx/sceJpeg/sce_jpeg.cpp
    core/libs/prx/sceMpeg/sce_mpeg.cpp
    core/libs/prx/sceMpeg/sce_mpegbase.cpp
    core/libs/prx/sceMpeg/sce_psmf.cpp
    core/libs/prx/sceMpeg/sce_psmf_player.cpp
    core/libs/prx/sceMpeg/video_output.cpp
    core/libs/prx/sceCatalog/sce_catalog.cpp
    core/libs/prx/sceCrypto/sce_crypto.cpp
    core/libs/prx/sceCrypto/sce_sfmt.cpp
    core/libs/prx/sceCrypto/sce_deflt.cpp
    third_party/sfmt/SFMT.c
    core/libs/prx/sceParse/sce_parse.cpp
    core/libs/prx/sceUserExtended/sce_user_extended.cpp
    core/libs/prx/sceVideocodec/sce_videocodec.cpp
    core/libs/prx/sceKernelDrivers/sce_kernel_drivers.cpp
    core/libs/prx/sceNpAndSys/sce_np_and_sys.cpp
    core/libs/prx/scePspsdkExtended/sce_pspsdk_extended.cpp
    core/libs/prx/scePsplibdoc/sce_psplibdoc.cpp
    core/libs/prx/sceCoreExtras/sce_core_extras.cpp
    core/libs/prx/sceSysclib/sce_sysclib.cpp
    core/libs/prx/sceKernelCoreDrivers/sce_kernel_core_drivers.cpp
    core/libs/prx/sceDmacMan/sce_dmac_man.cpp
    core/libs/prx/sceKernelAliases/sce_kernel_aliases.cpp
    core/libs/prx/sceKernelHwDrivers/sce_kernel_hw_drivers.cpp
    core/libs/prx/sceSysreg/sce_sysreg.cpp
    core/libs/prx/sceKernelWaveC/sce_kernel_wave_c.cpp
    core/libs/prx/sceUmdNand/sce_umd_nand.cpp
    core/libs/prx/sceNetWaveE/sce_net_wave_e.cpp
    core/libs/prx/sceWaveF/sce_wave_f.cpp
    core/libs/prx/sceWaveG/sce_wave_g.cpp
    core/libs/prx/sceWaveH/sce_wave_h.cpp
    core/libs/prx/scePafWaveI/sce_paf_wave_i.cpp
    core/libs/prx/scePafStdlib/sce_paf_stdlib.cpp
    core/libs/prx/sceVshHw/sce_vsh_hw.cpp
    core/libs/prx/sceVshTraceCatalog/sce_vsh_trace_catalog.cpp
    core/libs/prx/sceMusicCommon/sce_music_common.cpp
)
target_include_directories(anypsp_prx PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_include_directories(anypsp_prx SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minimp3)
target_include_directories(anypsp_prx SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sfmt)
set_source_files_properties(third_party/sfmt/SFMT.c PROPERTIES COMPILE_DEFINITIONS SFMT_MEXP=19937)
target_link_libraries(anypsp_prx PUBLIC anypsp_runtime anypsp_nid anypsp_gpu anypsp_loader)
target_link_libraries(anypsp_prx PRIVATE anypsp_zlib_inflate anypsp_at3 anypsp_media)
if(WIN32)
    # sceAudio live output uses Win32 waveOut (no-op fallback on other platforms).
    target_link_libraries(anypsp_prx PUBLIC winmm)
endif()

if(ANYPSP_BUILD_NID_AUDIT)
    add_executable(anypsp-nid-dump tools/nid_dump.cpp)
    target_link_libraries(anypsp-nid-dump PRIVATE anypsp_prx)
    add_executable(anypsp-nid-alias-audit tools/nid_alias_audit.cpp)
    target_link_libraries(anypsp-nid-alias-audit PRIVATE anypsp_prx)
endif()

add_library(anypsp_recompiler STATIC
    core/recompiler/cfg.cpp
    core/recompiler/emitter.cpp
)
target_include_directories(anypsp_recompiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(anypsp_recompiler PUBLIC anypsp_loader anypsp_mips anypsp_nid)

# Speed of the software renderer, see tests/bench/ge_bench.cpp. Not part of the normal build.
add_executable(anypsp_ge_bench EXCLUDE_FROM_ALL tests/bench/ge_bench.cpp)
target_include_directories(anypsp_ge_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(anypsp_ge_bench PRIVATE anypsp_runtime anypsp_gpu)

# CLI tool: anypsp-recomp
add_executable(anypsp-recomp
    core/recompiler/main.cpp
)
target_link_libraries(anypsp-recomp PRIVATE anypsp_recompiler anypsp_runtime)

# The launcher: a window with all games
add_library(anypsp_library STATIC core/launcher/library.cpp core/launcher/firmware.cpp)
target_include_directories(anypsp_library PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/core)
target_link_libraries(anypsp_library PUBLIC anypsp_loader anypsp_runtime)
if(WIN32)
    add_executable(anypsp-launcher WIN32
        core/launcher/main.cpp
        core/launcher/build_job.cpp
    )
    target_compile_definitions(anypsp-launcher PRIVATE UNICODE _UNICODE
        ANYPSP_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(anypsp-launcher PRIVATE anypsp_library d2d1 dwrite windowscodecs ole32 shell32)
    if(MINGW)
        target_link_options(anypsp-launcher PRIVATE -municode) # starts at wWinMain()
    endif()
endif()

if(ANYPSP_BUILD_TESTS)
    enable_testing()

    add_executable(anypsp_unit_tests
        tests/unit/test_main.cpp
        tests/unit/test_nid_and_loader.cpp
        tests/unit/test_mips_decoder.cpp
        tests/unit/test_vfpu.cpp
        tests/unit/test_runtime_and_gpu.cpp
        tests/unit/test_music_common.cpp
        tests/unit/test_sce_mp3.cpp
        tests/unit/test_fonts.cpp
        tests/unit/test_small_libraries.cpp
        tests/unit/test_menu.cpp
        tests/unit/test_home_network.cpp
    tests/unit/test_local_network.cpp
        tests/unit/test_http.cpp
        tests/unit/test_inet_stack.cpp
        tests/unit/test_media.cpp
        tests/unit/test_program_file.cpp
        tests/unit/test_sound_decoders.cpp
        tests/unit/test_sce_io.cpp
        tests/unit/test_hash_utils.cpp
        tests/unit/test_random_utils.cpp
        tests/unit/test_sce_rtc.cpp
        tests/unit/test_driver_exports.cpp
        tests/unit/test_firmware_exports.cpp
        tests/unit/test_paf_libraries.cpp
        tests/unit/test_ge.cpp
        tests/unit/test_cheats.cpp
        tests/unit/test_host_settings.cpp
        tests/unit/test_launcher.cpp
        tests/unit/test_sce_deflt.cpp
        tests/unit/test_threadman_and_utility.cpp
        tests/unit/test_utility_dialogs.cpp
        tests/unit/test_guest_runtime.cpp
    )
    target_link_libraries(anypsp_unit_tests PRIVATE
        anypsp_library
        anypsp_recompiler
        anypsp_media
        anypsp_prx
        anypsp_runtime
        anypsp_gpu
        anypsp_mips
        anypsp_loader
        anypsp_nid
    )
    target_include_directories(anypsp_unit_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    add_test(NAME anypsp_unit_tests COMMAND anypsp_unit_tests)

    # Integration test: builds synthetic MIPS ELF -> recompiles with anypsp-recomp ->
    # compiles generated C++20 -> links against anypsp_runtime + anypsp_prx -> executes & checks output.
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_FOUND)
        add_test(
            NAME anypsp_integration_e2e
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/run_e2e.py
                --recomp $<TARGET_FILE:anypsp-recomp>
                --source-dir ${CMAKE_CURRENT_SOURCE_DIR}
                --build-dir ${CMAKE_CURRENT_BINARY_DIR}
                --config $<CONFIG>
        )
        add_test(
            NAME anypsp_diagnostics_cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/diagnostics.py
                summary
                ${CMAKE_CURRENT_SOURCE_DIR}/docs/run-report-fixtures/stop-missing-nid.json
                --json
        )
        add_test(
            NAME anypsp_progress_cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/progress.py
                --json
        )
        add_test(
            NAME anypsp_run_report_cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/run_report.py
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/run_report_sample.json
        )
        add_test(
            NAME anypsp_vsh_trace_cli
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/vsh_trace_report.py
                --root ${CMAKE_CURRENT_SOURCE_DIR}
                --trace ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/vsh_trace_sample.log
                --json ${CMAKE_CURRENT_BINARY_DIR}/vsh_trace_sample_report.json
                --markdown ${CMAKE_CURRENT_BINARY_DIR}/vsh_trace_sample_report.md
                --quiet
        )
        add_test(
            NAME anypsp_music_browser_report
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/test_music_browser_report.py
        )
        add_test(
            NAME anypsp_music_browser_text_analyze
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/test_music_browser_text_analyze.py
        )
    endif()
endif()

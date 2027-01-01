#include <cstdlib>

#include "libs/prx/prx_registry.hpp"
#include "libs/prx/sceKernel/load_exec.hpp"
#include "libs/prx/sceKernel/sysmem.hpp"

namespace anypsp::prx {

void register_sce_ge_driver_exports(nid::NidRegistry& reg);
void register_sce_ctrl_driver_exports(nid::NidRegistry& reg);
void register_sce_virtual_audio(nid::NidRegistry& reg);
void register_sce_impose_state(nid::NidRegistry& reg);
void register_music_common_alarm_accessors(nid::NidRegistry& reg);
void register_sce_utility_aliases(nid::NidRegistry& reg);
void register_sce_sfmt(nid::NidRegistry& reg);
void register_sce_deflt(nid::NidRegistry& reg);
void register_sce_ccc(nid::NidRegistry& reg);
void register_sce_gu(nid::NidRegistry& reg);
void register_sce_paf_stdio(nid::NidRegistry& reg);
void register_sce_driver_state(nid::NidRegistry& reg);
void register_sce_custom_firmware(nid::NidRegistry& reg);
void register_sce_custom_firmware_names(nid::NidRegistry& reg);
void register_sce_extra_exports(nid::NidRegistry& reg);
void register_sce_firmware_nids(nid::NidRegistry& reg);
void register_menu_drivers(nid::NidRegistry& reg);

void register_all_prx_modules(nid::NidRegistry& reg) {
    register_sce_kernel(reg);
    register_module_manager(reg);
    register_sce_io(reg);
    register_sce_display(reg);
    register_sce_ge(reg);
    register_sce_ctrl(reg);
    register_sce_audio(reg);
    register_sce_rtc(reg);
    register_sce_power(reg);
    register_sce_umd(reg);
    register_sce_usb(reg);
    register_sce_usb_cam(reg);
    register_sce_sys_event(reg);
    register_sce_http_storage(reg);
    register_sce_utility(reg);
    register_sce_net(reg);
    register_sce_net_adhoc(reg);
    register_sce_reg(reg);
    register_sce_sas(reg);
    register_sce_font(reg);
    register_sce_mp3(reg);
    register_sce_dmac(reg);
    register_stdio_for_user(reg);
    register_kernel_library(reg);
    register_sce_peripheral(reg);
    register_sce_http(reg);
    register_sce_extra(reg);
    register_sce_heap(reg);
    register_sce_extended(reg);
    register_sce_media(reg);
    register_sce_aac(reg);
    register_sce_mp4(reg);
    register_sce_jpeg(reg);
    register_sce_mpeg(reg);
    register_sce_mpegbase(reg);
    register_sce_psmf(reg);
    register_sce_psmf_player(reg);
    register_sce_atrac(reg);
    register_sce_audiocodec(reg);
    register_sce_catalog(reg);
    register_sce_crypto(reg);
    register_sce_sfmt(reg);
    register_sce_parse(reg);
    register_sce_user_extended(reg);
    register_sce_usb_gps(reg);
    register_sce_kernel_drivers(reg);
    register_sce_np_and_sys(reg);
    register_sce_pspsdk_extended(reg);
    register_sce_psplibdoc(reg);
    register_sce_core_extras(reg);
    register_sce_sysclib(reg);
    register_sce_kernel_core_drivers(reg);
    register_sce_dmac_man(reg);
    register_sce_kernel_hw_drivers(reg);
    register_sce_sysreg_wave_b(reg);
    register_sce_kernel_wave_c(reg);
    register_sce_umd_nand(reg);
    register_sce_net_wave_e(reg);
    register_sce_wave_f(reg);
    register_sce_wave_g(reg);
    register_sce_wave_h(reg);
    register_sce_videocodec(reg);
    register_sce_paf_wave_i(reg);
    register_sce_paf_stdlib(reg);
    register_sce_kernel_aliases(reg);
    // Stateful VSH hardware / kernel driver handlers override earlier safe
    // stubs before the trace catalog resolves its hardware-NID aliases.
    register_sce_vsh_hw(reg);
    // Must run last: aliases hardware NIDs observed in VSH traces onto handlers
    // registered by the modules above.
    register_sce_vsh_trace_catalog(reg);
    // Apply the PSPSDK driver exports after the generic catalogs and stubs.
    register_sce_ge_driver_exports(reg);
    register_sce_ctrl_driver_exports(reg);
    register_sce_virtual_audio(reg);
    register_sce_impose_state(reg);
    register_music_common_alarm_accessors(reg);
    // Replace legacy utility entries after catalog registration.
    register_sce_utility_aliases(reg);
    register_sce_deflt(reg);
    register_sce_kernel_heap(reg);
    register_sysmem(reg);
    register_sce_ccc(reg);
    register_sce_gu(reg);
    register_sce_paf_stdio(reg);
    register_sce_driver_state(reg);
    register_sce_custom_firmware(reg);
    register_sce_custom_firmware_names(reg);
    register_sce_net_lib(reg);
    register_sce_extra_exports(reg);
    // Must stay last: it copies handlers registered by everything above.
    register_sce_firmware_nids(reg);
    register_menu_starts(reg);
    register_menu_drivers(reg);
    reg.finish_by_name();
    if (const char* path = std::getenv("ANYPSP_TRACE_CALLS")) reg.trace_calls(path, start_request().has_value());
}

} // namespace anypsp::prx

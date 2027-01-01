#pragma once

#include "libs/nid/nid_registry.hpp"

namespace anypsp::prx {

void register_sce_kernel(nid::NidRegistry& reg);
void register_sce_io(nid::NidRegistry& reg);
void register_sce_display(nid::NidRegistry& reg);
void register_sce_ge(nid::NidRegistry& reg);
void register_sce_ctrl(nid::NidRegistry& reg);
void register_sce_audio(nid::NidRegistry& reg);
void register_sce_rtc(nid::NidRegistry& reg);
void register_sce_power(nid::NidRegistry& reg);
void register_sce_umd(nid::NidRegistry& reg);
void register_sce_usb(nid::NidRegistry& reg);
void register_sce_usb_cam(nid::NidRegistry& reg);
void register_sce_sys_event(nid::NidRegistry& reg);
void register_sce_http_storage(nid::NidRegistry& reg);
void register_sce_net_lib(nid::NidRegistry& reg);
void register_sce_utility(nid::NidRegistry& reg);
void register_sce_net(nid::NidRegistry& reg);
void register_sce_net_adhoc(nid::NidRegistry& reg);
void register_sce_reg(nid::NidRegistry& reg);
void register_sce_sas(nid::NidRegistry& reg);
void register_sce_font(nid::NidRegistry& reg);
void register_sce_heap(nid::NidRegistry& reg);
void register_sce_mp3(nid::NidRegistry& reg);
void register_sce_dmac(nid::NidRegistry& reg);
void register_stdio_for_user(nid::NidRegistry& reg);
void register_kernel_library(nid::NidRegistry& reg);
void reg_interrupt_kernel_aliases(nid::NidRegistry& reg);
void reg_io_kernel_aliases(nid::NidRegistry& reg);
void reg_threadman_kernel_aliases(nid::NidRegistry& reg);
void register_sce_kernel_heap(nid::NidRegistry& reg);
void register_module_manager(nid::NidRegistry& reg);
void register_sce_peripheral(nid::NidRegistry& reg);
void register_sce_http(nid::NidRegistry& reg);
void register_sce_extra(nid::NidRegistry& reg);
void register_sce_extended(nid::NidRegistry& reg);
void register_sce_media(nid::NidRegistry& reg);
void register_sce_aac(nid::NidRegistry& reg);
void register_sce_mp4(nid::NidRegistry& reg);
void register_sce_jpeg(nid::NidRegistry& reg);
void register_sce_mpeg(nid::NidRegistry& reg);
void register_sce_mpegbase(nid::NidRegistry& reg);
void register_sce_psmf(nid::NidRegistry& reg);
void register_sce_psmf_player(nid::NidRegistry& reg);
void register_sce_atrac(nid::NidRegistry& reg);
void register_sce_audiocodec(nid::NidRegistry& reg);
void register_sce_videocodec(nid::NidRegistry& reg);
void register_sce_catalog(nid::NidRegistry& reg);
void register_sce_crypto(nid::NidRegistry& reg);
void register_sce_parse(nid::NidRegistry& reg);
void register_sce_user_extended(nid::NidRegistry& reg);
void register_sce_usb_gps(nid::NidRegistry& reg);
void register_sce_kernel_drivers(nid::NidRegistry& reg);
void register_sce_np_and_sys(nid::NidRegistry& reg);
void register_sce_pspsdk_extended(nid::NidRegistry& reg);
void register_sce_psplibdoc(nid::NidRegistry& reg);
void register_sce_core_extras(nid::NidRegistry& reg);
void register_sce_sysclib(nid::NidRegistry& reg);
void register_sce_kernel_core_drivers(nid::NidRegistry& reg);
void register_sce_dmac_man(nid::NidRegistry& reg);
void register_sce_kernel_aliases(nid::NidRegistry& reg);
void register_sce_kernel_hw_drivers(nid::NidRegistry& reg);
void register_sce_sysreg_wave_b(nid::NidRegistry& reg);
void register_sce_kernel_wave_c(nid::NidRegistry& reg);
void register_sce_umd_nand(nid::NidRegistry& reg);
void register_sce_net_wave_e(nid::NidRegistry& reg);
void register_sce_wave_f(nid::NidRegistry& reg);
void register_sce_wave_g(nid::NidRegistry& reg);
void register_sce_wave_h(nid::NidRegistry& reg);
void register_sce_paf_wave_i(nid::NidRegistry& reg);
void register_sce_paf_stdlib(nid::NidRegistry& reg);
void register_sce_vsh_hw(nid::NidRegistry& reg);
void register_sce_vsh_trace_catalog(nid::NidRegistry& reg);

/// Registers all built-in native HLE PRX modules.
void register_all_prx_modules(nid::NidRegistry& reg);

} // namespace anypsp::prx

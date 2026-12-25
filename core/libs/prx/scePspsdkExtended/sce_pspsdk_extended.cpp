#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

namespace anypsp::prx {
namespace {

// Clean-room catalog of additional PSP APIs harvested from pspdev/pspsdk (BSD-3-Clause).
// Registered with implemented=false so docs/dev/PROGRESS.md and progress-map.svg
// honestly distinguish cataloged-but-pending APIs (gray) from implemented ones (green).
void pspsdk_pending_stub(CpuContext* ctx) { ctx->r[2] = 0x8002013Cu; }

} // namespace

void register_sce_pspsdk_extended(nid::NidRegistry& reg) {
    // ExceptionManagerForKernel (7 pending APIs)
    // InitForKernel (8 pending APIs)
    // InterruptManagerForKernel (36 pending APIs)
    reg.register_handler("InterruptManagerForKernel", 0x53991063u, "InterruptManagerForKernel_53991063", &pspsdk_pending_stub, false);
    // IoFileMgrForKernel (11 pending APIs)
    // KDebugForKernel (20 pending APIs)
    // LflashFatfmt (1 pending APIs)
    // LoadCoreForKernel (31 pending APIs)
    // LoadExecForKernel (21 pending APIs)
    reg.register_handler("LoadExecForKernel", 0x11412288u, "LoadExecForKernel_11412288", &pspsdk_pending_stub, false);
    // ModuleMgrForKernel (15 pending APIs)
    // StdioForKernel (7 pending APIs)
    // SysMemForKernel (66 pending APIs)
    reg.register_handler("SysMemForKernel", 0x2F3B7611u, "SysMemForKernel_2F3B7611", &pspsdk_pending_stub, false);
    // SysTimerForKernel (9 pending APIs)
    // SysclibForKernel (24 pending APIs)
    // ThreadManForKernel (67 pending APIs)
    // UtilsForKernel (21 pending APIs)
    // UtilsForUser (14 pending APIs)
    // sceAmctrl_driver (2 pending APIs)
    reg.register_handler("sceAmctrl_driver", 0x9227EA79u, "sceAmctrl_driver_9227EA79", &pspsdk_pending_stub, false);
    reg.register_handler("sceAmctrl_driver", 0xE04ADD4Cu, "sceAmctrl_driver_E04ADD4C", &pspsdk_pending_stub, false);
    // sceAtrac3plus (1 pending APIs)
    // sceAudioRouting_driver (4 pending APIs)
    // sceAudio_driver (27 pending APIs)
    reg.register_handler("sceAudio_driver", 0x38553111u, "sceAudio_driver_38553111", &pspsdk_pending_stub, false);
    reg.register_handler("sceAudio_driver", 0x5C37C0AEu, "sceAudio_driver_5C37C0AE", &pspsdk_pending_stub, false);
    reg.register_handler("sceAudio_driver", 0xB011922Fu, "sceAudio_driver_B011922F", &pspsdk_pending_stub, false);
    reg.register_handler("sceAudio_driver", 0xE0727056u, "sceAudio_driver_E0727056", &pspsdk_pending_stub, false);
    // sceAudiocodec (2 pending APIs)
    reg.register_handler("sceAudiocodec", 0x6CD2A861u, "sceAudiocodec_6CD2A861", &pspsdk_pending_stub, false);
    // sceCtrl_driver (7 pending APIs)
    // sceDisplay (1 pending APIs)
    // sceDisplay_driver (8 pending APIs)
    reg.register_handler("sceDisplay_driver", 0x5B5AEFADu, "sceDisplay_driver_5B5AEFAD", &pspsdk_pending_stub, false);
    reg.register_handler("sceDisplay_driver", 0x63E22A26u, "sceDisplay_driver_63E22A26", &pspsdk_pending_stub, false);
    // sceGe_driver (6 pending APIs)
    // sceGe_user (1 pending APIs)
    // sceHprm (1 pending APIs)
    // sceHprm_driver (17 pending APIs)
    // sceHttp (29 pending APIs)
    reg.register_handler("sceHttp", 0xA909F2AEu, "sceHttp_A909F2AE", &pspsdk_pending_stub, false);
    reg.register_handler("sceHttp", 0xCC920C12u, "sceHttp_CC920C12", &pspsdk_pending_stub, false);
    reg.register_handler("sceHttp", 0xD29163DAu, "sceHttp_D29163DA", &pspsdk_pending_stub, false);
    // sceIdStorage_driver (19 pending APIs)
    // sceImpose (6 pending APIs)
    reg.register_handler("sceImpose", 0xA9884B00u, "sceImpose_A9884B00", &pspsdk_pending_stub, false);
    reg.register_handler("sceImpose", 0xBB3F5DECu, "sceImpose_BB3F5DEC", &pspsdk_pending_stub, false);
    reg.register_handler("sceImpose", 0xFCD44963u, "sceImpose_FCD44963", &pspsdk_pending_stub, false);
    reg.register_handler("sceImpose", 0xFF1A2F07u, "sceImpose_FF1A2F07", &pspsdk_pending_stub, false);
    // sceImpose_driver (21 pending APIs)
    // sceJpeg (1 pending APIs)
    // sceKermitFlashfs_driver (1 pending APIs)
    reg.register_handler("sceKermitFlashfs_driver", 0x78D76B63u, "sceKermitFlashfs_driver_78D76B63", &pspsdk_pending_stub, false);
    // sceKermitMemory_driver (3 pending APIs)
    reg.register_handler("sceKermitMemory_driver", 0x80E1240Au, "sceKermitMemory_driver_80E1240A", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitMemory_driver", 0x90B662D0u, "sceKermitMemory_driver_90B662D0", &pspsdk_pending_stub, false);
    // sceKermitMsfs_driver (6 pending APIs)
    reg.register_handler("sceKermitMsfs_driver", 0x1A4DC9B7u, "sceKermitMsfs_driver_1A4DC9B7", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitMsfs_driver", 0x7668D90Cu, "sceKermitMsfs_driver_7668D90C", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitMsfs_driver", 0x93B61A29u, "sceKermitMsfs_driver_93B61A29", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitMsfs_driver", 0xBE954163u, "sceKermitMsfs_driver_BE954163", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitMsfs_driver", 0xC1B4213Au, "sceKermitMsfs_driver_C1B4213A", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitMsfs_driver", 0xEAD1D2C6u, "sceKermitMsfs_driver_EAD1D2C6", &pspsdk_pending_stub, false);
    // sceKermitPeripheral (3 pending APIs)
    reg.register_handler("sceKermitPeripheral", 0x4A26B7C8u, "sceKermitPeripheral_4A26B7C8", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral", 0xC0EBC631u, "sceKermitPeripheral_C0EBC631", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral", 0xD27C5E03u, "sceKermitPeripheral_D27C5E03", &pspsdk_pending_stub, false);
    // sceKermitPeripheral_driver (18 pending APIs)
    reg.register_handler("sceKermitPeripheral_driver", 0x0648E1A3u, "sceKermitPeripheral_driver_0648E1A3", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x15F5C107u, "sceKermitPeripheral_driver_15F5C107", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x1617E966u, "sceKermitPeripheral_driver_1617E966", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x20638B97u, "sceKermitPeripheral_driver_20638B97", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x4A26B7C8u, "sceKermitPeripheral_driver_4A26B7C8", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x55D690DDu, "sceKermitPeripheral_driver_55D690DD", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x61BEA1D2u, "sceKermitPeripheral_driver_61BEA1D2", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x65D98A21u, "sceKermitPeripheral_driver_65D98A21", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x675DB2C1u, "sceKermitPeripheral_driver_675DB2C1", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x6D6AA215u, "sceKermitPeripheral_driver_6D6AA215", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x76BE2E28u, "sceKermitPeripheral_driver_76BE2E28", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x8C7903E7u, "sceKermitPeripheral_driver_8C7903E7", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0x9EF7501Du, "sceKermitPeripheral_driver_9EF7501D", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0xAB29C68Bu, "sceKermitPeripheral_driver_AB29C68B", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0xB778DB22u, "sceKermitPeripheral_driver_B778DB22", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0xB93A88E2u, "sceKermitPeripheral_driver_B93A88E2", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0xC6F8B4E1u, "sceKermitPeripheral_driver_C6F8B4E1", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermitPeripheral_driver", 0xD0A69002u, "sceKermitPeripheral_driver_D0A69002", &pspsdk_pending_stub, false);
    // sceKermit_driver (5 pending APIs)
    reg.register_handler("sceKermit_driver", 0x4C3A362Du, "sceKermit_driver_4C3A362D", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermit_driver", 0x9DDD7DCAu, "sceKermit_driver_9DDD7DCA", &pspsdk_pending_stub, false);
    reg.register_handler("sceKermit_driver", 0xD69C50BBu, "sceKermit_driver_D69C50BB", &pspsdk_pending_stub, false);
    // sceLibFont (1 pending APIs)
    // sceMpeg (5 pending APIs)
    // sceMpegbase (2 pending APIs)
    reg.register_handler("sceMpegbase", 0xAC9E717Eu, "sceMpegbase_AC9E717E", &pspsdk_pending_stub, false);
    // sceMpegbase_driver (10 pending APIs)
    reg.register_handler("sceMpegbase_driver", 0xAC9E717Eu, "sceMpegbase_driver_AC9E717E", &pspsdk_pending_stub, false);
    // sceNand_driver (39 pending APIs)
    // sceNetInet (6 pending APIs)
    // sceNet_lib (95 pending APIs)
    // scePaf (677 pending APIs)
    reg.register_handler("scePaf", 0x16033F84u, "scePaf_16033F84", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0x503BA324u, "scePaf_503BA324", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0x60CBB63Fu, "scePaf_60CBB63F", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0x6840D208u, "scePaf_6840D208", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0x6DD28F44u, "scePaf_6DD28F44", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0x891B7F7Fu, "scePaf_891B7F7F", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0xB9383A25u, "scePaf_B9383A25", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0xD6CDB3BBu, "scePaf_D6CDB3BB", &pspsdk_pending_stub, false);
    reg.register_handler("scePaf", 0xF93D4E1Fu, "scePaf_F93D4E1F", &pspsdk_pending_stub, false);
    // scePower (3 pending APIs)
    // scePower_driver (64 pending APIs)
    reg.register_handler("scePower_driver", 0x0CD21B1Fu, "scePower_driver_0CD21B1F", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0x165CE085u, "scePower_driver_165CE085", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0x23436A4Au, "scePower_driver_23436A4A", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0x2875994Bu, "scePower_driver_2875994B", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0x2B51FE2Fu, "scePower_driver_2B51FE2F", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0x442BFBACu, "scePower_driver_442BFBAC", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0x78A1A796u, "scePower_driver_78A1A796", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0xE8E4E204u, "scePower_driver_E8E4E204", &pspsdk_pending_stub, false);
    reg.register_handler("scePower_driver", 0xFD18A0FFu, "scePower_driver_FD18A0FF", &pspsdk_pending_stub, false);
    // sceReg_driver (19 pending APIs)
    // sceRtc_driver (54 pending APIs)
    // sceSysEventForKernel (3 pending APIs)
    // sceSyscon_driver (115 pending APIs)
    reg.register_handler("sceSyscon_driver", 0x9C4E3CA9u, "sceSyscon_driver_9C4E3CA9", &pspsdk_pending_stub, false);
    // sceSysreg_driver (143 pending APIs)
    reg.register_handler("sceSysreg_driver", 0x2112E686u, "sceSysreg_driver_2112E686", &pspsdk_pending_stub, false);
    reg.register_handler("sceSysreg_driver", 0x55B18B84u, "sceSysreg_driver_55B18B84", &pspsdk_pending_stub, false);
    reg.register_handler("sceSysreg_driver", 0x7B9E9A53u, "sceSysreg_driver_7B9E9A53", &pspsdk_pending_stub, false);
    reg.register_handler("sceSysreg_driver", 0x7BDF0556u, "sceSysreg_driver_7BDF0556", &pspsdk_pending_stub, false);
    reg.register_handler("sceSysreg_driver", 0x8D0FED1Eu, "sceSysreg_driver_8D0FED1E", &pspsdk_pending_stub, false);
    reg.register_handler("sceSysreg_driver", 0xA46E9CA8u, "sceSysreg_driver_A46E9CA8", &pspsdk_pending_stub, false);
    // sceUmd (35 pending APIs)
    // sceUsbAcc_driver (2 pending APIs)
    // sceUsbAcc_internal (5 pending APIs)
    // sceUsbBus_driver (9 pending APIs)
    // sceUsbCam (4 pending APIs)
    // sceUsbGps_driver (12 pending APIs)
    // sceUsb_driver (10 pending APIs)
    // sceUtility_netparam_internal (4 pending APIs)
    // sceVaudio (2 pending APIs)
    reg.register_handler("sceVaudio", 0x504E4745u, "sceVaudio_504E4745", &pspsdk_pending_stub, false);
    reg.register_handler("sceVaudio", 0xE8E78DC8u, "sceVaudio_E8E78DC8", &pspsdk_pending_stub, false);
    // sceVshBridge (62 pending APIs)
    reg.register_handler("sceVshBridge", 0x7C1658F2u, "sceVshBridge_7C1658F2", &pspsdk_pending_stub, false);
    // sceWlanDrv_lib (18 pending APIs)
    reg.register_handler("sceWlanDrv_lib", 0x2D0FAE4Eu, "sceWlanDrv_lib_2D0FAE4E", &pspsdk_pending_stub, false);
    reg.register_handler("sceWlanDrv_lib", 0x40B0AA4Au, "sceWlanDrv_lib_40B0AA4A", &pspsdk_pending_stub, false);
    reg.register_handler("sceWlanDrv_lib", 0x4C14BACAu, "sceWlanDrv_lib_4C14BACA", &pspsdk_pending_stub, false);
    reg.register_handler("sceWlanDrv_lib", 0x56F467CAu, "sceWlanDrv_lib_56F467CA", &pspsdk_pending_stub, false);
    reg.register_handler("sceWlanDrv_lib", 0x5BAA1FE5u, "sceWlanDrv_lib_5BAA1FE5", &pspsdk_pending_stub, false);
    reg.register_handler("sceWlanDrv_lib", 0x81579D36u, "sceWlanDrv_lib_81579D36", &pspsdk_pending_stub, false);
}

} // namespace anypsp::prx

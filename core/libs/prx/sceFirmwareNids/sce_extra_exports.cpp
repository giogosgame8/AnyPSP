// Exports of known libraries that PSPLibDoc does not list. They are documented
// by PPSSPP, JPCSP, uOFW and its installer, which is also where the NIDs of
// the firmware variants below come from.
#include "libs/prx/prx_registry.hpp"
#include "runtime/cpu_context.hpp"

#include <cstdint>

namespace anypsp::prx {
namespace {

void not_implemented(CpuContext* ctx) { ctx->r[2] = 0x8002013Au; }

/// The PSP is little endian, so both directions swap.
void net_swap32(CpuContext* ctx) {
    const uint32_t v = ctx->r[4];
    ctx->r[2] = (v << 24) | ((v & 0xFF00u) << 8) | ((v >> 8) & 0xFF00u) | (v >> 24);
}
void net_swap16(CpuContext* ctx) { ctx->r[2] = ((ctx->r[4] & 0xFFu) << 8) | ((ctx->r[4] >> 8) & 0xFFu); }

} // namespace

void register_sce_extra_exports(nid::NidRegistry& reg) {
    reg.register_by_name("sceNet", "sceNetHtonl", &net_swap32);
    reg.register_by_name("sceNet", "sceNetNtohl", &net_swap32);
    reg.register_by_name("sceNet", "sceNetHtons", &net_swap16);
    reg.register_by_name("sceNet", "sceNetNtohs", &net_swap16);

    reg.register_firmware_variants("sceCtrl", "sceCtrlPeekBufferPositive", "sceCtrl", 0x3A622550u, {0xC4AAD55Fu});
    reg.register_firmware_variants("sceCtrl", "sceCtrlReadBufferPositive", "sceCtrl", 0x1F803938u, {0x454455ACu});
    reg.register_firmware_variants("sceCtrl", "sceCtrlSetSamplingMode", "sceCtrl", 0x1F4011E6u, {0x28E71A16u});
    reg.register_firmware_variants("sceCtrl", "sceCtrlSetSamplingCycle", "sceCtrl", 0x6A2774F3u, {0x6D74BF08u});
    reg.register_firmware_variants("sceGe_user", "sceGeEdramGetHwSize", "sceGe_driver", 0x547EC5F0u, {0x547EC5F0u});
    reg.register_firmware_variants("sceGe_user", "sceGeEdramSetSize", "sceGe_driver", 0xD8633888u, {0xD8633888u});
    reg.register_firmware_variants("InterruptManager", "sceKernelIsSubInterruptOccured", "InterruptManagerForKernel", 0x4351DD4Eu, {0xD938A4ECu});
    reg.register_firmware_variants("ModuleMgrForKernel", "sceKernelLoadModuleVSH", "ModuleMgrForKernel", 0xD5DDAB1Fu, {0xCCDE84A8u, 0xFE586962u, 0x329C89DBu, 0x8909A807u, 0xBDFEEC4Fu});
    reg.register_firmware_variants("SysMemForKernel", "sceKernelGetModel", "SysMemForKernel", 0x6373995Du, {0xDA07DC6Eu, 0x4823B9D9u, 0xA3B0B6BCu});
    reg.register_firmware_variants("SysMemForKernel", "sceKernelSetParamSfo", "SysMemForKernel", 0xF91FE6AAu, {0xC2460DD5u});
    reg.register_firmware_variants("sceUmd", "sceUmdCancelWaitDriveStat", "sceUmd", 0x6AF9B50Au, {0x35B13E16u, 0x145DBD8Cu});
    reg.register_firmware_variants("sceUmd", "sceUmdWaitDriveStatWithTimer", "sceUmd", 0x56202973u, {0x6592E954u, 0xF0E95430u});
    reg.register_firmware_variants("sceUmd", "sceUmdWaitDriveStatCB", "sceUmd", 0x4A9E5E29u, {0x74145046u, 0xFAAA2DC6u});

    reg.register_handler("sceATRAC3plus_Library", 0xD5C28CC0u, "sceAtracReleaseResources", &not_implemented, false);
    reg.register_handler("IoFileMgrForKernel", 0xE4D75BC0u, "g_deleted_error", &not_implemented, false);
    reg.register_handler("InterruptManagerForKernel", 0x201A1A19u, "intInfo", &not_implemented, false);
    reg.register_handler("ExceptionManagerForKernel", 0x6437D22Au, "ExcepManCB", &not_implemented, false);
    reg.register_handler("LoadExecForUser", 0xAA5FC85Bu, "sceKernelLoadExecNpDrm", &not_implemented, false);
    reg.register_handler("sceSysreg_driver", 0xA9997109u, "sceSysregMeResetEnable371", &not_implemented, false);
    reg.register_handler("sceSysreg_driver", 0x76220E94u, "sceSysregMeResetDisable371", &not_implemented, false);
    reg.register_handler("sceSysreg_driver", 0x3199CF1Cu, "sceSysregMeBusClockEnable371", &not_implemented, false);
    reg.register_handler("sceCcc", 0x0A00ECF9u, "sceCccSwprintfSJIS", &not_implemented, false);
    reg.register_handler("sceCcc", 0x3AEC5274u, "sceCccSwprintfUTF8", &not_implemented, false);
    reg.register_handler("sceCcc", 0x6CBB36A0u, "sceCccVswprintfUTF8", &not_implemented, false);
    reg.register_handler("sceCcc", 0xBDC4D699u, "sceCccVswprintfSJIS", &not_implemented, false);
    // The layout of the SHA-256 context is not documented.
    reg.register_handler("sceSha256", 0x5368F1BCu, "sceSha256BlockInit", &not_implemented, false);
    reg.register_handler("sceSha256", 0x7310DDCFu, "sceSha256BlockUpdate", &not_implemented, false);
    reg.register_handler("sceSha256", 0x82C67FB3u, "sceSha256BlockResult", &not_implemented, false);
    reg.register_handler("sceLibUpdateDL", 0xA3000F72u, "sceUpdateDownloadCreateCtx", &not_implemented, false);
    reg.register_handler("sceLibUpdateDL", 0x782EF929u, "sceUpdateDownloadDeleteCtx", &not_implemented, false);
    reg.register_handler("sceLibUpdateDL", 0xC3E1C200u, "sceUpdateDownloadSetBuildNum", &not_implemented, false);
    reg.register_handler("sceLibUpdateDL", 0xB2EC0E06u, "sceUpdateDownloadSetProductCode", &not_implemented, false);
    reg.register_handler("sceLibUpdateDL", 0xC6BFE5B8u, "sceUpdateDownloadSetRange", &not_implemented, false);
    reg.register_handler("sceLibUpdateDL", 0x59106229u, "sceUpdateDownloadSetUrl", &not_implemented, false);
    reg.register_handler("sceUtility", 0xE1BC175Eu, "sceUtility_E1BC175E", &not_implemented, false);
    reg.register_handler("sceUtility", 0x43E521B7u, "sceUtility_43E521B7", &not_implemented, false);
    reg.register_handler("sceUtility", 0xDB4149EEu, "sceUtility_DB4149EE", &not_implemented, false);
    reg.register_handler("sceUtility", 0xCFE7C460u, "sceUtility_CFE7C460", &not_implemented, false);
    reg.register_handler("sceUtility", 0x05E242A1u, "sceUtility_05E242A1", &not_implemented, false);
    reg.register_handler("sceUtility", 0x644B513Bu, "sceUtility_644B513B", &not_implemented, false);
    reg.register_handler("sceUtility", 0x043EBE3Eu, "sceUtility_043EBE3E", &not_implemented, false);
    reg.register_handler("LoadExecForKernel", 0xAE9EFC0Du, "LoadExecForKernel_AE9EFC0D", &not_implemented, false);
    reg.register_handler("sceHprm", 0x089FDFA4u, "sceHprm_089FDFA4", &not_implemented, false);
    reg.register_handler("scePsmfPlayer", 0x340C12CBu, "scePsmfPlayer_340C12CB", &not_implemented, false);
    reg.register_handler("LoadCoreForKernel", 0xB95FA50Du, "LoadCoreForKernel_B95FA50D", &not_implemented, false);
    reg.register_handler("syslib", 0x1D4042A5u, "syslib_1D4042A5", &not_implemented, false);
    reg.register_handler("sceLFatFs_driver", 0xE63DDEB5u, "sceLFatFs_driver_E63DDEB5", &not_implemented, false);
    reg.register_handler("ThreadManForKernel", 0x921B7ACDu, "ThreadManForKernel_921B7ACD", &not_implemented, false);
    reg.register_handler("sceUmd", 0x004F4BE5u, "sceUmd_004F4BE5", &not_implemented, false);
    reg.register_handler("sceUmd", 0x24E838BAu, "sceUmd_24E838BA", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0xD37B6422u, "sceUmdMan_driver_D37B6422", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0x6A1FB0DDu, "sceUmdMan_driver_6A1FB0DD", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0x7DF4C4DAu, "sceUmdMan_driver_7DF4C4DA", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0xF7A0D0D9u, "sceUmdMan_driver_F7A0D0D9", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0x4FFAB8DAu, "sceUmdMan_driver_4FFAB8DA", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0x454E1B06u, "sceUmdMan_driver_454E1B06", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0xE52119E7u, "sceUmdMan_driver_E52119E7", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0x7AD43944u, "sceUmdMan_driver_7AD43944", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0x42D993ACu, "sceUmdMan_driver_42D993AC", &not_implemented, false);
    reg.register_handler("sceUmdMan_driver", 0x26C75616u, "sceUmdMan_driver_26C75616", &not_implemented, false);
    // Known only from JPCSP.
    reg.register_handler("sceAta_driver", 0x0092958Du, "sceAta_driver_0092958D", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x1829BF5Du, "sceAta_driver_1829BF5D", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x2065EC41u, "sceAta_driver_2065EC41", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x2248D797u, "sceAta_driver_2248D797", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x2F403F95u, "sceAta_driver_2F403F95", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x33ADDDB5u, "sceAta_driver_33ADDDB5", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x372F6826u, "sceAta_driver_372F6826", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x55268789u, "sceAta_driver_55268789", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x56EFF1ADu, "sceAta_driver_56EFF1AD", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x585E69C2u, "sceAta_driver_585E69C2", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x64DA79EDu, "sceAta_driver_64DA79ED", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x6BC8735Fu, "sceAta_driver_6BC8735F", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x749BF82Fu, "sceAta_driver_749BF82F", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x78A45AD9u, "sceAta_driver_78A45AD9", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x790CA1AAu, "sceAta_driver_790CA1AA", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x7A307EE2u, "sceAta_driver_7A307EE2", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x7B9FECFAu, "sceAta_driver_7B9FECFA", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x7EAAF3DEu, "sceAta_driver_7EAAF3DE", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x807240E3u, "sceAta_driver_807240E3", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x8611DD55u, "sceAta_driver_8611DD55", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x8862E565u, "sceAta_driver_8862E565", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x8C975118u, "sceAta_driver_8C975118", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0x9C57F0F4u, "sceAta_driver_9C57F0F4", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xAA2E6A18u, "sceAta_driver_AA2E6A18", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xAD4EE538u, "sceAta_driver_AD4EE538", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xB750550Du, "sceAta_driver_B750550D", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xBB8C811Eu, "sceAta_driver_BB8C811E", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xBC04ADE2u, "sceAta_driver_BC04ADE2", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xC200327Eu, "sceAta_driver_C200327E", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xC68EDAA4u, "sceAta_driver_C68EDAA4", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xC8B7A389u, "sceAta_driver_C8B7A389", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xCB7D083Bu, "sceAta_driver_CB7D083B", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xD1F7BE40u, "sceAta_driver_D1F7BE40", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xD3AB80C2u, "sceAta_driver_D3AB80C2", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xD9CB3246u, "sceAta_driver_D9CB3246", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xDE774356u, "sceAta_driver_DE774356", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xE568A604u, "sceAta_driver_E568A604", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xEBAEAAE8u, "sceAta_driver_EBAEAAE8", &not_implemented, false);
    reg.register_handler("sceAta_driver", 0xFB9EA525u, "sceAta_driver_FB9EA525", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0x3EB2A14Du, "sceHibariSetPollingMode", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0x3EE467E2u, "sceHibariSeqIntr", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0x5F9F4128u, "sceHibariDisplayOn", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0x722367A3u, "sceHibariResetSeq", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0x8CD96FBCu, "sceHibariGetDisplayStatus", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0x8FA42787u, "sceHibariResetEnable", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0xB38576DDu, "sceHibariSeqSync", &not_implemented, false);
    reg.register_handler("sceHibari_driver", 0xC06EA555u, "sceHibariDisplayOff", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x16594684u, "sceAdhocBBGMCreateSessionKey", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x23E4659Bu, "sceAdhocBBAuth4", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x4B54EAADu, "sceAdhocBBAuth1", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x6DD7339Au, "sceAdhocBBInit", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x8ABE3445u, "sceAdhocBBAuth5", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x9BF0C95Du, "sceAdhocBBAuth2", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x9BF1A0A4u, "sceAdhocBBGMDecrypt", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0x9DE8C8CDu, "sceAdhocBBGMEncrypt", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0xC3981EE1u, "sceAdhocBBAuth3", &not_implemented, false);
    reg.register_handler("sceMemab_driver", 0xD57856A7u, "sceAdhocBBShutdown", &not_implemented, false);
    reg.register_handler("sceFpu", 0x3AF6984Au, "sceFpu_3AF6984A", &not_implemented, false);
    reg.register_handler("sceFpu", 0x6CF7A73Fu, "sceFpu_6CF7A73F", &not_implemented, false);
    reg.register_handler("sceFpu", 0xB9EEFCEAu, "sceFpu_B9EEFCEA", &not_implemented, false);
}

} // namespace anypsp::prx

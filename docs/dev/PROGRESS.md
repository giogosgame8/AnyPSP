# AnyPSP Progress & Coverage

Measured across functions **known & declared** in `core/libs/prx` and opcodes in `core/mips/decoder.hpp`
(matching the coverage methodology of `boykopovar/AnyPS5`).

![AnyPSP Status Map](progress-map.svg)

## Summary

| Area | Declared / Found | Working / Implemented | Stubbed / Pending | Coverage |
|------|-----------------|----------------------|-------------------|----------|
| **PRX NIDs** | 3835 | 1889 | 1946 | **49.26%** |
| **MIPS / FPU / VFPU Opcodes** | 162 | 162 | 0 | **100.00%** |

## PRX Library Breakdown

| Library | Declared | Implemented | Stubbed | Coverage |
|---------|----------|-------------|---------|----------|
| `ArkCtrl` | 4 | 4 | 0 | 100.0% |
| `ExceptionManagerForKernel` | 8 | 1 | 7 | 12.5% |
| `InitForKernel` | 11 | 3 | 8 | 27.3% |
| `InterruptManager` | 9 | 9 | 0 | 100.0% |
| `InterruptManagerForKernel` | 59 | 23 | 36 | 39.0% |
| `IoFileMgrForKernel` | 43 | 32 | 11 | 74.4% |
| `IoFileMgrForUser` | 37 | 37 | 0 | 100.0% |
| `KDebugForKernel` | 20 | 0 | 20 | 0.0% |
| `KUBridge` | 2 | 2 | 0 | 100.0% |
| `Kernel_Library` | 18 | 18 | 0 | 100.0% |
| `LflashFatfmt` | 1 | 0 | 1 | 0.0% |
| `LoadCoreForKernel` | 31 | 0 | 31 | 0.0% |
| `LoadExecForKernel` | 26 | 5 | 21 | 19.2% |
| `LoadExecForUser` | 3 | 3 | 0 | 100.0% |
| `ModuleMgrForKernel` | 24 | 9 | 15 | 37.5% |
| `ModuleMgrForUser` | 14 | 14 | 0 | 100.0% |
| `StdioForKernel` | 15 | 8 | 7 | 53.3% |
| `StdioForUser` | 11 | 11 | 0 | 100.0% |
| `SysMemForKernel` | 78 | 12 | 66 | 15.4% |
| `SysMemUserForUser` | 14 | 14 | 0 | 100.0% |
| `SysTimerForKernel` | 9 | 0 | 9 | 0.0% |
| `SysclibForKernel` | 43 | 19 | 24 | 44.2% |
| `SysclibForUser` | 6 | 6 | 0 | 100.0% |
| `SystemCtrlForKernel` | 34 | 34 | 0 | 100.0% |
| `SystemCtrlForUser` | 18 | 18 | 0 | 100.0% |
| `ThreadManForKernel` | 135 | 68 | 67 | 50.4% |
| `ThreadManForUser` | 150 | 150 | 0 | 100.0% |
| `UtilsForKernel` | 39 | 18 | 21 | 46.1% |
| `UtilsForUser` | 26 | 12 | 14 | 46.1% |
| `sceATRAC3plus_Library` | 37 | 37 | 0 | 100.0% |
| `sceAac` | 15 | 15 | 0 | 100.0% |
| `sceAdler` | 1 | 1 | 0 | 100.0% |
| `sceAmctrl_driver` | 9 | 7 | 2 | 77.8% |
| `sceAtrac3plus` | 40 | 39 | 1 | 97.5% |
| `sceAudio` | 38 | 38 | 0 | 100.0% |
| `sceAudioRouting` | 4 | 4 | 0 | 100.0% |
| `sceAudioRouting_driver` | 4 | 0 | 4 | 0.0% |
| `sceAudio_driver` | 27 | 0 | 27 | 0.0% |
| `sceAudiocodec` | 8 | 6 | 2 | 75.0% |
| `sceCcc` | 28 | 28 | 0 | 100.0% |
| `sceChkreg_driver` | 4 | 4 | 0 | 100.0% |
| `sceChnnlsv` | 6 | 6 | 0 | 100.0% |
| `sceCtrl` | 22 | 22 | 0 | 100.0% |
| `sceCtrl_driver` | 29 | 22 | 7 | 75.9% |
| `sceDeflt` | 12 | 12 | 0 | 100.0% |
| `sceDisplay` | 24 | 23 | 1 | 95.8% |
| `sceDisplay_driver` | 31 | 23 | 8 | 74.2% |
| `sceDmac` | 2 | 2 | 0 | 100.0% |
| `sceFont` | 23 | 23 | 0 | 100.0% |
| `sceG729` | 12 | 12 | 0 | 100.0% |
| `sceGameUpdate` | 4 | 4 | 0 | 100.0% |
| `sceGe_driver` | 24 | 18 | 6 | 75.0% |
| `sceGe_user` | 19 | 18 | 1 | 94.7% |
| `sceHeap` | 10 | 10 | 0 | 100.0% |
| `sceHprm` | 9 | 8 | 1 | 88.9% |
| `sceHprm_driver` | 18 | 1 | 17 | 5.6% |
| `sceHttp` | 85 | 56 | 29 | 65.9% |
| `sceIdStorage_driver` | 20 | 1 | 19 | 5.0% |
| `sceImpose` | 18 | 12 | 6 | 66.7% |
| `sceImpose_driver` | 23 | 2 | 21 | 8.7% |
| `sceJpeg` | 14 | 13 | 1 | 92.9% |
| `sceKermitFlashfs_driver` | 1 | 0 | 1 | 0.0% |
| `sceKermitMemory_driver` | 3 | 0 | 3 | 0.0% |
| `sceKermitMsfs_driver` | 6 | 0 | 6 | 0.0% |
| `sceKermitPeripheral` | 3 | 0 | 3 | 0.0% |
| `sceKermitPeripheral_driver` | 18 | 0 | 18 | 0.0% |
| `sceKermit_driver` | 5 | 0 | 5 | 0.0% |
| `sceLibFont` | 29 | 28 | 1 | 96.5% |
| `sceLibFttt` | 28 | 28 | 0 | 100.0% |
| `sceMd5` | 4 | 4 | 0 | 100.0% |
| `sceMePower_driver` | 1 | 1 | 0 | 100.0% |
| `sceMp3` | 25 | 25 | 0 | 100.0% |
| `sceMp4` | 37 | 37 | 0 | 100.0% |
| `sceMpeg` | 60 | 55 | 5 | 91.7% |
| `sceMpegbase` | 9 | 7 | 2 | 77.8% |
| `sceMpegbase_driver` | 10 | 0 | 10 | 0.0% |
| `sceMt19937` | 2 | 2 | 0 | 100.0% |
| `sceNand_driver` | 39 | 0 | 39 | 0.0% |
| `sceNet` | 8 | 8 | 0 | 100.0% |
| `sceNetAdhoc` | 26 | 26 | 0 | 100.0% |
| `sceNetAdhocDiscover` | 6 | 6 | 0 | 100.0% |
| `sceNetAdhocMatching` | 16 | 16 | 0 | 100.0% |
| `sceNetAdhocctl` | 22 | 22 | 0 | 100.0% |
| `sceNetApctl` | 21 | 21 | 0 | 100.0% |
| `sceNetApctl_lib` | 5 | 5 | 0 | 100.0% |
| `sceNetIfhandle` | 2 | 2 | 0 | 100.0% |
| `sceNetIfhandle_lib` | 2 | 2 | 0 | 100.0% |
| `sceNetInet` | 30 | 24 | 6 | 80.0% |
| `sceNetResolver` | 11 | 11 | 0 | 100.0% |
| `sceNet_lib` | 107 | 12 | 95 | 11.2% |
| `sceNp` | 5 | 5 | 0 | 100.0% |
| `sceNpAuth` | 2 | 2 | 0 | 100.0% |
| `sceNpDrm` | 6 | 6 | 0 | 100.0% |
| `sceNpMatching2` | 21 | 21 | 0 | 100.0% |
| `sceOpenPSID` | 2 | 2 | 0 | 100.0% |
| `sceOpenPSID_driver` | 2 | 2 | 0 | 100.0% |
| `sceP3da` | 3 | 3 | 0 | 100.0% |
| `scePaf` | 677 | 0 | 677 | 0.0% |
| `sceParseHttp` | 2 | 2 | 0 | 100.0% |
| `sceParseUri` | 4 | 4 | 0 | 100.0% |
| `scePower` | 56 | 53 | 3 | 94.6% |
| `scePower_driver` | 64 | 0 | 64 | 0.0% |
| `scePsmf` | 27 | 27 | 0 | 100.0% |
| `scePsmfPlayer` | 28 | 28 | 0 | 100.0% |
| `scePspNpDrm_user` | 6 | 6 | 0 | 100.0% |
| `sceReg` | 20 | 20 | 0 | 100.0% |
| `sceReg_driver` | 19 | 0 | 19 | 0.0% |
| `sceRtc` | 46 | 46 | 0 | 100.0% |
| `sceRtc_driver` | 55 | 1 | 54 | 1.8% |
| `sceSasCore` | 32 | 32 | 0 | 100.0% |
| `sceSfmt19937` | 6 | 6 | 0 | 100.0% |
| `sceSha256` | 1 | 1 | 0 | 100.0% |
| `sceSircs` | 4 | 4 | 0 | 100.0% |
| `sceSsl` | 12 | 12 | 0 | 100.0% |
| `sceSuspendForKernel` | 6 | 6 | 0 | 100.0% |
| `sceSuspendForUser` | 6 | 6 | 0 | 100.0% |
| `sceSysEventForKernel` | 5 | 2 | 3 | 40.0% |
| `sceSyscon_driver` | 115 | 0 | 115 | 0.0% |
| `sceSysreg_driver` | 151 | 8 | 143 | 5.3% |
| `sceUmd` | 35 | 0 | 35 | 0.0% |
| `sceUmdUser` | 18 | 18 | 0 | 100.0% |
| `sceUsb` | 10 | 10 | 0 | 100.0% |
| `sceUsbAcc` | 2 | 2 | 0 | 100.0% |
| `sceUsbAcc_driver` | 2 | 0 | 2 | 0.0% |
| `sceUsbAcc_internal` | 5 | 0 | 5 | 0.0% |
| `sceUsbBus_driver` | 9 | 0 | 9 | 0.0% |
| `sceUsbCam` | 54 | 50 | 4 | 92.6% |
| `sceUsbGps` | 13 | 13 | 0 | 100.0% |
| `sceUsbGps_driver` | 12 | 0 | 12 | 0.0% |
| `sceUsbMic` | 7 | 7 | 0 | 100.0% |
| `sceUsb_driver` | 10 | 0 | 10 | 0.0% |
| `sceUsbstor` | 1 | 1 | 0 | 100.0% |
| `sceUsbstorBoot` | 9 | 9 | 0 | 100.0% |
| `sceUtility` | 100 | 100 | 0 | 100.0% |
| `sceUtility_netparam_internal` | 4 | 0 | 4 | 0.0% |
| `sceVaudio` | 8 | 6 | 2 | 75.0% |
| `sceVaudio_driver` | 6 | 6 | 0 | 100.0% |
| `sceVideocodec` | 12 | 12 | 0 | 100.0% |
| `sceVshBridge` | 65 | 3 | 62 | 4.6% |
| `sceWlanDrv` | 3 | 3 | 0 | 100.0% |
| `sceWlanDrv_lib` | 21 | 3 | 18 | 14.3% |
| `semaphore` | 2 | 2 | 0 | 100.0% |

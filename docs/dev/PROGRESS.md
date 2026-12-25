# AnyPSP Progress & Coverage

Measured across functions **known & declared** in `core/libs/prx` and opcodes in `core/mips/decoder.hpp`
(matching the coverage methodology of `boykopovar/AnyPS5`).

![AnyPSP Status Map](progress-map.svg)

## Summary

| Area | Declared / Found | Working / Implemented | Stubbed / Pending | Coverage |
|------|-----------------|----------------------|-------------------|----------|
| **PRX NIDs** | 1799 | 1132 | 667 | **62.92%** |
| **MIPS / FPU / VFPU Opcodes** | 149 | 149 | 0 | **100.00%** |

## PRX Library Breakdown

| Library | Declared | Implemented | Stubbed | Coverage |
|---------|----------|-------------|---------|----------|
| `ExceptionManagerForKernel` | 1 | 0 | 1 | 0.0% |
| `InitForKernel` | 3 | 0 | 3 | 0.0% |
| `InterruptManager` | 9 | 9 | 0 | 100.0% |
| `InterruptManagerForKernel` | 23 | 0 | 23 | 0.0% |
| `IoFileMgrForKernel` | 32 | 0 | 32 | 0.0% |
| `IoFileMgrForUser` | 37 | 37 | 0 | 100.0% |
| `KUBridge` | 2 | 2 | 0 | 100.0% |
| `Kernel_Library` | 18 | 18 | 0 | 100.0% |
| `LoadExecForKernel` | 5 | 0 | 5 | 0.0% |
| `LoadExecForUser` | 3 | 3 | 0 | 100.0% |
| `ModuleMgrForKernel` | 9 | 0 | 9 | 0.0% |
| `ModuleMgrForUser` | 14 | 14 | 0 | 100.0% |
| `StdioForKernel` | 8 | 0 | 8 | 0.0% |
| `StdioForUser` | 11 | 11 | 0 | 100.0% |
| `SysMemForKernel` | 12 | 0 | 12 | 0.0% |
| `SysMemUserForUser` | 14 | 14 | 0 | 100.0% |
| `SysclibForKernel` | 19 | 0 | 19 | 0.0% |
| `ThreadManForKernel` | 68 | 0 | 68 | 0.0% |
| `ThreadManForUser` | 150 | 150 | 0 | 100.0% |
| `UtilsForKernel` | 18 | 0 | 18 | 0.0% |
| `UtilsForUser` | 12 | 12 | 0 | 100.0% |
| `sceATRAC3plus_Library` | 37 | 0 | 37 | 0.0% |
| `sceAac` | 15 | 15 | 0 | 100.0% |
| `sceAdler` | 1 | 1 | 0 | 100.0% |
| `sceAmctrl_driver` | 7 | 0 | 7 | 0.0% |
| `sceAtrac3plus` | 39 | 19 | 20 | 48.7% |
| `sceAudio` | 38 | 38 | 0 | 100.0% |
| `sceAudioRouting` | 4 | 4 | 0 | 100.0% |
| `sceAudiocodec` | 6 | 6 | 0 | 100.0% |
| `sceCcc` | 28 | 11 | 17 | 39.3% |
| `sceChkreg_driver` | 4 | 0 | 4 | 0.0% |
| `sceChnnlsv` | 6 | 6 | 0 | 100.0% |
| `sceCtrl` | 22 | 22 | 0 | 100.0% |
| `sceCtrl_driver` | 22 | 0 | 22 | 0.0% |
| `sceDeflt` | 12 | 12 | 0 | 100.0% |
| `sceDisplay` | 23 | 23 | 0 | 100.0% |
| `sceDisplay_driver` | 23 | 0 | 23 | 0.0% |
| `sceDmac` | 2 | 2 | 0 | 100.0% |
| `sceFont` | 23 | 23 | 0 | 100.0% |
| `sceG729` | 12 | 12 | 0 | 100.0% |
| `sceGameUpdate` | 4 | 0 | 4 | 0.0% |
| `sceGe_driver` | 18 | 0 | 18 | 0.0% |
| `sceGe_user` | 18 | 18 | 0 | 100.0% |
| `sceHeap` | 10 | 10 | 0 | 100.0% |
| `sceHprm` | 8 | 8 | 0 | 100.0% |
| `sceHprm_driver` | 1 | 0 | 1 | 0.0% |
| `sceHttp` | 56 | 56 | 0 | 100.0% |
| `sceIdStorage_driver` | 1 | 0 | 1 | 0.0% |
| `sceImpose` | 12 | 12 | 0 | 100.0% |
| `sceImpose_driver` | 2 | 0 | 2 | 0.0% |
| `sceJpeg` | 13 | 13 | 0 | 100.0% |
| `sceLibFont` | 28 | 0 | 28 | 0.0% |
| `sceLibFttt` | 28 | 0 | 28 | 0.0% |
| `sceMd5` | 4 | 4 | 0 | 100.0% |
| `sceMePower_driver` | 1 | 0 | 1 | 0.0% |
| `sceMp3` | 25 | 25 | 0 | 100.0% |
| `sceMp4` | 37 | 12 | 25 | 32.4% |
| `sceMpeg` | 55 | 28 | 27 | 50.9% |
| `sceMpegbase` | 7 | 7 | 0 | 100.0% |
| `sceMt19937` | 2 | 2 | 0 | 100.0% |
| `sceNet` | 8 | 8 | 0 | 100.0% |
| `sceNetAdhoc` | 26 | 26 | 0 | 100.0% |
| `sceNetAdhocDiscover` | 6 | 6 | 0 | 100.0% |
| `sceNetAdhocMatching` | 16 | 16 | 0 | 100.0% |
| `sceNetAdhocctl` | 22 | 22 | 0 | 100.0% |
| `sceNetApctl` | 21 | 21 | 0 | 100.0% |
| `sceNetApctl_lib` | 5 | 0 | 5 | 0.0% |
| `sceNetIfhandle` | 2 | 0 | 2 | 0.0% |
| `sceNetIfhandle_lib` | 2 | 0 | 2 | 0.0% |
| `sceNetInet` | 24 | 24 | 0 | 100.0% |
| `sceNetResolver` | 11 | 11 | 0 | 100.0% |
| `sceNet_lib` | 12 | 0 | 12 | 0.0% |
| `sceNpDrm` | 6 | 0 | 6 | 0.0% |
| `sceOpenPSID` | 2 | 2 | 0 | 100.0% |
| `sceOpenPSID_driver` | 2 | 0 | 2 | 0.0% |
| `sceP3da` | 3 | 3 | 0 | 100.0% |
| `sceParseHttp` | 2 | 2 | 0 | 100.0% |
| `sceParseUri` | 4 | 4 | 0 | 100.0% |
| `scePower` | 53 | 53 | 0 | 100.0% |
| `scePsmf` | 27 | 5 | 22 | 18.5% |
| `scePsmfPlayer` | 28 | 0 | 28 | 0.0% |
| `scePspNpDrm_user` | 6 | 0 | 6 | 0.0% |
| `sceReg` | 20 | 20 | 0 | 100.0% |
| `sceRtc` | 46 | 46 | 0 | 100.0% |
| `sceRtc_driver` | 1 | 0 | 1 | 0.0% |
| `sceSasCore` | 32 | 3 | 29 | 9.4% |
| `sceSfmt19937` | 6 | 6 | 0 | 100.0% |
| `sceSha256` | 1 | 1 | 0 | 100.0% |
| `sceSircs` | 4 | 4 | 0 | 100.0% |
| `sceSsl` | 12 | 12 | 0 | 100.0% |
| `sceSuspendForKernel` | 6 | 0 | 6 | 0.0% |
| `sceSuspendForUser` | 6 | 6 | 0 | 100.0% |
| `sceSysEventForKernel` | 2 | 0 | 2 | 0.0% |
| `sceSysreg_driver` | 8 | 0 | 8 | 0.0% |
| `sceUmdUser` | 18 | 18 | 0 | 100.0% |
| `sceUsb` | 10 | 10 | 0 | 100.0% |
| `sceUsbAcc` | 2 | 2 | 0 | 100.0% |
| `sceUsbCam` | 50 | 20 | 30 | 40.0% |
| `sceUsbGps` | 13 | 0 | 13 | 0.0% |
| `sceUsbMic` | 7 | 0 | 7 | 0.0% |
| `sceUsbstor` | 1 | 1 | 0 | 100.0% |
| `sceUsbstorBoot` | 9 | 9 | 0 | 100.0% |
| `sceUtility` | 100 | 100 | 0 | 100.0% |
| `sceVaudio` | 6 | 6 | 0 | 100.0% |
| `sceVaudio_driver` | 6 | 0 | 6 | 0.0% |
| `sceVideocodec` | 12 | 0 | 12 | 0.0% |
| `sceVshBridge` | 3 | 0 | 3 | 0.0% |
| `sceWlanDrv` | 3 | 3 | 0 | 100.0% |
| `sceWlanDrv_lib` | 3 | 3 | 0 | 100.0% |
| `semaphore` | 2 | 0 | 2 | 0.0% |

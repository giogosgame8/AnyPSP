# AnyPSP Progress & Coverage

Measured across functions **known & declared** in `core/libs/prx` and opcodes in `core/mips/decoder.hpp`
(matching the coverage methodology of `boykopovar/AnyPS5`).

![AnyPSP Status Map](progress-map.svg)

## Summary

| Area | Declared / Found | Working / Implemented | Stubbed / Pending | Coverage |
|------|-----------------|----------------------|-------------------|----------|
| **PRX NIDs** | 673 | 673 | 0 | **100.00%** |
| **MIPS / FPU / VFPU Opcodes** | 149 | 149 | 0 | **100.00%** |

## PRX Library Breakdown

| Library | Declared | Implemented | Stubbed | Coverage |
|---------|----------|-------------|---------|----------|
| `InterruptManager` | 4 | 4 | 0 | 100.0% |
| `IoFileMgrForUser` | 28 | 28 | 0 | 100.0% |
| `KUBridge` | 2 | 2 | 0 | 100.0% |
| `Kernel_Library` | 6 | 6 | 0 | 100.0% |
| `LoadExecForUser` | 3 | 3 | 0 | 100.0% |
| `ModuleMgrForUser` | 5 | 5 | 0 | 100.0% |
| `StdioForUser` | 3 | 3 | 0 | 100.0% |
| `SysMemUserForUser` | 8 | 8 | 0 | 100.0% |
| `ThreadManForUser` | 84 | 84 | 0 | 100.0% |
| `UtilsForUser` | 12 | 12 | 0 | 100.0% |
| `sceAac` | 13 | 13 | 0 | 100.0% |
| `sceAtrac3plus` | 19 | 19 | 0 | 100.0% |
| `sceAudio` | 20 | 20 | 0 | 100.0% |
| `sceAudiocodec` | 5 | 5 | 0 | 100.0% |
| `sceCcc` | 11 | 11 | 0 | 100.0% |
| `sceChnnlsv` | 6 | 6 | 0 | 100.0% |
| `sceCtrl` | 11 | 11 | 0 | 100.0% |
| `sceDeflt` | 12 | 12 | 0 | 100.0% |
| `sceDisplay` | 14 | 14 | 0 | 100.0% |
| `sceDmac` | 2 | 2 | 0 | 100.0% |
| `sceFont` | 23 | 23 | 0 | 100.0% |
| `sceG729` | 10 | 10 | 0 | 100.0% |
| `sceGe_user` | 15 | 15 | 0 | 100.0% |
| `sceHeap` | 10 | 10 | 0 | 100.0% |
| `sceHprm` | 6 | 6 | 0 | 100.0% |
| `sceHttp` | 23 | 23 | 0 | 100.0% |
| `sceImpose` | 7 | 7 | 0 | 100.0% |
| `sceJpeg` | 5 | 5 | 0 | 100.0% |
| `sceMp3` | 16 | 16 | 0 | 100.0% |
| `sceMp4` | 12 | 12 | 0 | 100.0% |
| `sceMpeg` | 28 | 28 | 0 | 100.0% |
| `sceMpegbase` | 1 | 1 | 0 | 100.0% |
| `sceNet` | 7 | 7 | 0 | 100.0% |
| `sceNetAdhoc` | 16 | 16 | 0 | 100.0% |
| `sceNetAdhocMatching` | 11 | 11 | 0 | 100.0% |
| `sceNetAdhocctl` | 14 | 14 | 0 | 100.0% |
| `sceNetApctl` | 6 | 6 | 0 | 100.0% |
| `sceNetInet` | 24 | 24 | 0 | 100.0% |
| `sceNetResolver` | 7 | 7 | 0 | 100.0% |
| `sceOpenPSID` | 1 | 1 | 0 | 100.0% |
| `sceP3da` | 3 | 3 | 0 | 100.0% |
| `scePower` | 30 | 30 | 0 | 100.0% |
| `scePsmf` | 5 | 5 | 0 | 100.0% |
| `sceReg` | 12 | 12 | 0 | 100.0% |
| `sceRtc` | 18 | 18 | 0 | 100.0% |
| `sceSasCore` | 3 | 3 | 0 | 100.0% |
| `sceSsl` | 2 | 2 | 0 | 100.0% |
| `sceSuspendForUser` | 4 | 4 | 0 | 100.0% |
| `sceUmdUser` | 9 | 9 | 0 | 100.0% |
| `sceUsb` | 6 | 6 | 0 | 100.0% |
| `sceUsbCam` | 20 | 20 | 0 | 100.0% |
| `sceUsbstorBoot` | 5 | 5 | 0 | 100.0% |
| `sceUtility` | 34 | 34 | 0 | 100.0% |
| `sceVaudio` | 6 | 6 | 0 | 100.0% |
| `sceWlanDrv` | 3 | 3 | 0 | 100.0% |
| `sceWlanDrv_lib` | 3 | 3 | 0 | 100.0% |

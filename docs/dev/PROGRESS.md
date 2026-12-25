# AnyPSP Progress & Coverage

Measured across functions **known & declared** in `core/libs/prx` and opcodes in `core/mips/decoder.hpp`
(matching the coverage methodology of `boykopovar/AnyPS5`).

![AnyPSP Status Map](progress-map.svg)

## Summary

| Area | Declared / Found | Working / Implemented | Stubbed / Pending | Coverage |
|------|-----------------|----------------------|-------------------|----------|
| **PRX NIDs** | 62 | 62 | 0 | **100.00%** |
| **MIPS / FPU / VFPU Opcodes** | 107 | 107 | 0 | **100.00%** |

## PRX Library Breakdown

| Library | Declared | Implemented | Stubbed | Coverage |
|---------|----------|-------------|---------|----------|
| `IoFileMgrForUser` | 8 | 8 | 0 | 100.0% |
| `LoadExecForUser` | 1 | 1 | 0 | 100.0% |
| `ModuleMgrForUser` | 1 | 1 | 0 | 100.0% |
| `SysMemUserForUser` | 3 | 3 | 0 | 100.0% |
| `ThreadManForUser` | 17 | 17 | 0 | 100.0% |
| `UtilsForUser` | 1 | 1 | 0 | 100.0% |
| `sceAtrac3plus` | 1 | 1 | 0 | 100.0% |
| `sceAudio` | 3 | 3 | 0 | 100.0% |
| `sceAudiocodec` | 1 | 1 | 0 | 100.0% |
| `sceCtrl` | 4 | 4 | 0 | 100.0% |
| `sceDisplay` | 6 | 6 | 0 | 100.0% |
| `sceGe_user` | 5 | 5 | 0 | 100.0% |
| `sceMpeg` | 1 | 1 | 0 | 100.0% |
| `scePower` | 7 | 7 | 0 | 100.0% |
| `sceRtc` | 3 | 3 | 0 | 100.0% |

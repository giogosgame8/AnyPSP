# AnyPSP Progress & Coverage

Measured across functions **known & declared** in `core/libs/prx` and opcodes in `core/mips/decoder.hpp`
(matching the coverage methodology of `boykopovar/AnyPS5`).

## Summary

| Area | Declared / Found | Working / Implemented | Stubbed / Pending | Coverage |
|------|-----------------|----------------------|-------------------|----------|
| **PRX NIDs** | 43 | 37 | 6 | **86.0%** |
| **MIPS / FPU / VFPU Opcodes** | 107 | 83 | 24 | **77.6%** |

## PRX Library Breakdown

| Library | Declared | Implemented | Stubbed | Coverage |
|---------|----------|-------------|---------|----------|
| `IoFileMgrForUser` | 8 | 6 | 2 | 75.0% |
| `LoadExecForUser` | 1 | 1 | 0 | 100.0% |
| `ModuleMgrForUser` | 1 | 0 | 1 | 0.0% |
| `SysMemUserForUser` | 3 | 3 | 0 | 100.0% |
| `ThreadManForUser` | 11 | 11 | 0 | 100.0% |
| `UtilsForUser` | 1 | 1 | 0 | 100.0% |
| `sceAtrac3plus` | 1 | 0 | 1 | 0.0% |
| `sceAudio` | 3 | 3 | 0 | 100.0% |
| `sceAudiocodec` | 1 | 0 | 1 | 0.0% |
| `sceCtrl` | 3 | 3 | 0 | 100.0% |
| `sceDisplay` | 3 | 3 | 0 | 100.0% |
| `sceGe_user` | 3 | 3 | 0 | 100.0% |
| `sceMpeg` | 1 | 0 | 1 | 0.0% |
| `sceRtc` | 3 | 3 | 0 | 100.0% |

## Decoded Opcodes Pending Execution

`Bgezal`, `Bgezall`, `Bitrev`, `Bltzal`, `Bltzall`, `Break`, `Clo`, `Clz`, `Ext`, `FpuLwc1`, `FpuMfc1`, `FpuMtc1`, `FpuSwc1`, `Ins`, `Lwl`, `Lwr`, `Madd`, `Maddu`, `Msub`, `Msubu`, `Rotr`, `Rotrv`, `Swl`, `Swr`

# Roadmap

> Status: 2026-12-27 (branch `deepseek-work`). NID/opcode counts come from
> `tools/progress.py`; VSH-trace counts come from `tools/vsh_trace_report.py` run on a
> real VSH session capture (66 modules, 124 import libraries, 1,989 unique import NIDs).
> The raw trace log is **not** committed - only public interface/NID observations are.

## v0.1.0 - Foundation (Done)
- [x] ELF32/PRX loader, relocations, `sceModuleInfo`, `.lib.ent`/`.lib.stub` parser
- [x] SHA-1 NID helper and registry
- [x] Allegrex integer + FPU/VFPU metadata decoder
- [x] Static recompiler (`anypsp-recomp`) emitting readable C++20 with delay-slot accuracy
- [x] `CpuContext`, `GuestMemory`, `DispatchTable`, fallback interpreter, `DiagnosticsReporter`
- [x] Core HLE PRX modules (`sceKernel`, `sceIo`, `sceDisplay`, `sceGe`, `sceCtrl`, `sceAudio`, `sceMedia`)
- [x] GE display-list parser & pluggable `GeBackend` interface
- [x] End-to-end synthetic ELF recompilation & native execution test
- [x] `tools/diagnostics.py` JSON summary CLI
- [x] Clean-room PSPSDK VSH/media NID tracer plugin (`tools/psp_vsh_tracer` -> `vsh_tracer.prx`) with CI build workflow
- [x] `tools/vsh_trace_report.py` - VSH trace vs. registry gap report (imports/exports, PSPLibDoc name resolution)
- [x] Trace-driven VSH NID catalog (`core/libs/prx/sceVshTraceCatalog`): **1,989 / 1,989** import NIDs **and 4,857 / 4,857 export NIDs** observed in the trace are registered
  - Imports: 207 hardware-NID aliases onto existing handlers, 102 implemented directly as stateful handlers (`sceVshHw`), 663 pending catalog entries, 1,017 already covered
  - Exports: 245 aliases onto existing handlers, 104 implemented directly as stateful handlers (`sceVshHw`), 1,148 pending catalog entries, 3,360 already covered
  - Pending imports: 608 libdoc placeholders, 52 undocumented, 3 named; pending exports: 1,148 (661 `scePaf` + VSH internal modules; 105 undocumented got synthetic `lib_XXXXXXXX` names)
  - Driver libraries export APIs under NIDs that are not `SHA-1(symbol_name)`; earlier catalogs keyed those names at the SHA-1 NID, so the trace-observed NIDs are now re-keyed (`vt_alias`) onto the handlers that already existed
- [x] Stateful VSH hardware/kernel driver layer (`core/libs/prx/sceVshHw/sce_vsh_hw.cpp`): 206 clean-room handlers registered at the trace-observed hardware import/export NIDs
  - `sceSyscon_driver` (95): battery voltage/charge/temp/cycle/capacity/AD channels/serial, AC/USB/WLAN/Bluetooth/HR/HDD/DVE/LCD/tachyon power rails and switches, hold/WLAN/BT/power/UMD/GSensor callbacks, polling/voltage/GSensor registers (clock/alarm registers and `BatteryGetInfo` left as safe stubs - layout undocumented)
  - `SysMemForKernel` (65): UID objects + UID type inheritance (`CreateUID`, `CreateUIDtype*`, `DeleteUID`, `GetUIDname`, `RenameUID`, `IsKindOf`), UID type lookup/removal, UID hold/release reference counting, search by name, partition heap allocation + free-size accounting, memory block query (`QueryMemoryBlockInfo`/`QueryMemoryInfo`/`QueryMemoryPartitionInfo`) + head address/partition max-free, resize/separate/joint, ID list + heap/system info, global `SceGameInfo` (220-byte layout synced to guest memory) shared by QTGP2/QTGP3, DNAS, compiled-SDK/compiler version, replace-UMD/reboot/DDR flags, registered get-ID callback dispatch, `sceKernelMemset`, gprof/gcov function slots, UID control-block views, system status, deterministic xorshift random value
  - `InterruptManagerForKernel` (9): nesting level, user interrupt stack, syscall table slot, user-mode handler acceptance, interrupt logging flags, sub-interrupt monitor registration (before/after callbacks)
  - `sceMeMemory_driver` (3) / `sceMeWrapper_driver` (7) / `sceMePower_driver` (2) / `sceMeCore_driver` (1): synthetic ME bump allocator + boot flag, wrapper init/end state and forwarded malloc/calloc/free, AVC clock select and AVC power control (synced with Syscon AVC power state)
  - `sceDdr_driver` (3), `sceI2c_driver` (7), `sceUmd` (8), `IoFileMgrForKernel` (4), `scePower_driver` (1), `sceGe_driver` (1): DDR power-down/PLL, I2C clock/transfer/reset, UMD drive status/Detect callback id/event flag/medium check/disc info/replace permit-prohibit state, VFS-backed `sceIoValidateFd`/`sceIoTerminateFd`/`sceIoAddHook` hook list/`sceIoGetUID`, synchronous power-request completion, EDRAM base address
- [x] Cooperative fibers on POSIX via `ucontext` (`getcontext`/`makecontext`/`swapcontext`), matching Win32 `CreateFiber`/`SwitchToFiber` interleaving (verified by the unit test on Linux CI); inline fallback remains for other platforms
- [x] `tools/progress.py` lambda blind spot fixed: the 4 inline-lambda handlers in `sce_kernel.cpp` are now named locals and counted
- [x] `tools/progress.py` no longer counts constant-return handlers as real: registrations are replayed in `register_all_prx_modules` order, alias helpers (`lookup_user_handler`, `vt_alias`) inherit their target's class, and handlers whose entire body only writes constants / halts are reclassified from Green to Yellow (**2,539** constant-return stubs found; headline real coverage 6,699 → 4,160, 22.14% → 13.77%)
- [x] Stateful kernel/utility batch: `ThreadManForUser` rewritten with real thread/sema/event-flag/mutex/LwMutex/VTimer/alarm/FPL/VPL/Mbx/MsgPipe/callback state (**155 / 159** real; TLS pool and `_sceKernelReturnFrom*` remain documented stubs); `Kernel_Library` (**17 / 19**) and `InterruptManager` (**9 / 9**) model CPU interrupt enable/suspend depth, top-level + sub-interrupt handler tables and `QueryIntrHandlerInfo`; `InterruptManagerForKernel` (**57 / 147**) and `IoFileMgrForKernel` (**24 / 67**) now alias those real handlers (Io exports share the VFS with `IoFileMgrForUser`); `sceUtility` (**39 / 104**) has per-dialog headless status machines (InitStart -> RUNNING -> Update -> FINISHED -> ShutdownStart -> NONE) and module load/unload bookkeeping. Headline: 30,223 declared / **4,429 real (14.65%)** / 5,253 offline (2,202 constant-return) / 20,541 pending raw NIDs; unit tests 3,177 checks / 0 failures
- [x] Firmware NID coverage and `scePaf` libraries (2026-12-28). `tools/import_firmware_nids.py` reads PSPLibDoc checkouts ([pspdev](https://github.com/pspdev/psplibdoc), its PR #11, [Spenon-dev](https://github.com/Spenon-dev/PSPLibDoc), [artart78](https://github.com/artart78/PSPLibDoc)) and generates `sceFirmwareNids`: 5,846 NIDs of 872 functions now reach the handler of the same name, and 3,015 raw entries got their public name (still pending). New code:
  - `sceGu`: the libgu/libgum copy inside `paf.prx`, recording real GE lists (all but the undocumented `sceGumSetMatrixStack` and `sceGuDebugPrint`)
  - `scePafStdio`: the printf family including `%f` and wide strings, `FILE` streams over the VFS, `qsort`/`bsearch` with guest comparison functions, `strtok`
  - `sceCcc`: UTF-8/UTF-16/Shift-JIS conversion with the program's own JIS tables (was constant returns)
  - `sceGe`: `sceGeBreak`/`Continue`, `sceGeGetMtx`, list ids, breakpoint table; `sceDriverState`: LCD controller modes and timings, scePower voltage/clock limits, RTC callback slot
  - `tools/progress.py` counts the final state of each (library, NID) once, as the registry does, and reports distinct functions next to NIDs
- [x] Missing library search (2026-12-28). Every library of five PSPLibDoc databases (including PSPgo and the Vita's PSP emulator), PPSSPP, JPCSP, PSPSDK, rust-psp, uOFW, prxtool, PSPLINK, ARK-4, PRO CFW and Adrenaline was compared with the registry. Added as names only: `sceBase64` (imported by `libhttp` of firmware 1.00-1.52), `sceFpu`, and 37 libraries of custom firmware and PSPLINK. JPCSP's remaining library names are its own class names for `*_driver` libraries that were already declared; PPSSPP's `PopsBootCalls`/`pspeDebug` and ARK-4's `VitaCompat` have no documented exports. With code:
  - `sceCustomFirmware`: `SysclibForUser` (ARK-4's user C library), `SystemCtrl*` settings, load-exec, clock, deflate/gzip/LZ4, and `KUBridge` memory access, kernel calls and init queries
  - `sce_extra_exports.cpp`: `sceNetHtonl` family, `sceCtrl` 3.71 NIDs and other single exports PSPLibDoc lacks
  - `sceKernelFreePartitionMemory` returns memory to the heap (it was never reused before)
- [x] Real program bring-up (2026-12-28): programs built with the public PSPSDK toolchain run natively, including all 33 `gu` graphics samples tried from the SDK (`font`, `speed`, `splinesurface` and `zbufferfog` still show an empty scene). This needed:
  - Guest threads on their own stacks with priorities, blocking waits, timeouts, callbacks, alarms, vblank interrupts and a program exit that really stops (`run_guest_main`)
  - Arguments 5-8 read from `$t0`-`$t3` (PSP EABI) instead of the stack in `sceIoLseek`, `sceMpeg`, `sceMp3`, `sceParseHttp`, `sceDeflt` and `__udivmoddi4`
  - Float branches (`bc1f`/`bc1t`), which the emitter had turned into `if (false)`; FPU instructions and `switch` jump tables are now translated natively
  - The interpreter stopping at the end of a function it was entered in the middle of
  - A software GE that draws into the guest's own color/depth buffers: depth/stencil/alpha/color tests, clear mode, culling, blending, logic ops, fog, lighting, skinning, morphing, texture matrix/environment mapping, swizzled/paletted/DXT textures, block transfers, signals and finish callbacks
- [x] `sceSasCore` mixer (**29 / 32** real): VAG and PCM voices, pitch, ADSR envelopes, noise/square/triangle waves, pause/end flags. Reverb settings are stored but not synthesized; ATRAC3 voices are not decoded
- [x] `ThreadManForKernel` (**138 / 150**) shares the `ThreadManForUser` handlers; `SysclibForKernel` (**38 / 44**) string/memory/printf functions; `SysMemForKernel` heaps; `UtilsForKernel` gzip/deflate
- [x] 162 / 162 decoded MIPS + FPU + VFPU opcodes executed by the interpreter

## v0.2.0 - Bring-up & VFPU
- [ ] Full VFPU arithmetic, matrix, and prefix execution in the **emitter** (interpreter has VFPU + `vpfxs`/`vpfxt`/`vpfxd` prefixes; the emitter still delegates VFPU/FPU instructions to `interpret_one`)
- [ ] Jump-table recovery improvements for switch statements (CFG is now seeded from split `HI16`/`LO16` relocations and post-`jr ra` prologues, +40 functions on `psp-rust-raytracer`)
- [x] Cooperative fiber/thread switching across Windows Fibers & POSIX `ucontext` (Win32 `CreateFiber`/`SwitchToFiber` + POSIX `getcontext`/`makecontext`/`swapcontext`; inline fallback only on other platforms)
- [ ] Expanded `sceKernel` / `sceIo` / `sceRtc` / `sceUtils` NID coverage (stateful `sceKernel` memory/thread APIs, `sceFont`, `sceMp3`, `sceAtrac3plus`, VSH Syscon/SysMem driver state landed; VSH trace still shows 663 pending imports, largest `scePaf` 270, `vsh` 49, `sceVshBridge` 43, `sceUmdMan_driver` 35, `sceMgr_driver` 32, `SysMemForKernel` 31, `LoadCoreForKernel` 9, `ModuleMgrForKernel` 9)

## v0.3.0 - Graphics & Media
- [ ] OpenGL / Vulkan `GeBackend` implementation (software `SoftwareGeBackend` landed: 3D MVP + near-clip + viewport, scissor clipping, Z-test, alpha blend, RGB565/5551/4444 framebuffer flush to VRAM, textured `GU_SPRITES` with vertex-color modulation, GE vertex stride alignment, signed 8-bit positions, incremental `sceGeListUpdateStallAddr` execution)
- [ ] Texture swizzling & CLUT decoding (CLUT index transform + 16/32-bit texture decode landed; swizzled texture layouts still pending)
- [ ] Optional SDL2 input & audio backends (`sceAudio` has a zero-dependency Win32 `waveOut` ring-buffer output with virtual-clock fallback; `sceCtrl` samples are injectable; an optional SDL2 front-end is still open)
- [ ] `sceMpeg` / `sceAtrac3plus` / `sceAudiocodec` high-level media decoding (`sceMp3` and `sceAtrac3plus` handle/buffer/decode-counter state machines landed; actual codec decoding is still stubbed)
- [x] Procedural VSH music visualizer renderer (`core/audio/music_visualizer.*`: 256-point FFT, Wave Ribbon / Spectrum Bars / Oscilloscope modes)

## VSH bring-up track (from the real VSH trace capture)
Capture facts (own PSP, ARK-4/PRO, plain-text `vsh_trace.log`):
- 66 unique modules loaded (`sceSystemMemoryManager` ... `sysconf_plugin_module`), 14,750 lines
- Display snapshot: `480x272 fmt=3 bufW=512 fb=0x04000000 btns=0x02000000 cpu=333 bus=166 bat=90% chg=0`
- Imports: 124 libraries / 1,989 unique NIDs - **100.00%** registered (1,017 already covered + 102 stateful `sceVshHw` handlers + 207 aliases + 663 pending)
- Exports: 143 libraries / 4,857 unique NIDs - **100.00%** registered (3,360 already covered + 104 stateful `sceVshHw` handlers + 245 aliases + 1,148 pending)

Next opportunities, in priority order:
- [ ] VFPU: many vector instructions still decode to a generic opcode and VFPU branches (`bvf`/`bvt`) are not decoded, so the "162 / 162 opcodes" figure does not mean full VFPU support. Most commercial games depend on it
- [ ] GE: bezier/spline patches, bounding-box jumps, mipmaps and dithering
- [ ] A guest thread that spins without calling the kernel is never preempted
- [ ] VTimer handlers are stored but not fired
- [ ] Implement stateful handlers for the 663 pending imports. Largest groups: `scePaf` 270, `vsh` 49, `sceVshBridge` 43, `sceUmdMan_driver` 35, `sceMgr_driver` 32, `SysMemForKernel` 31, `sceAta_driver` 27, `sceMgVideo_driver` 24, `sceMSAudio_driver` 22, `sceVshCommonGui` 19, `sceVshCommonUtil` 19
- [ ] Upgrade the remaining **30 import aliases** + **33 export aliases** that still resolve to `*_ok`-style safe stubs. Imports: `LoadCoreForKernel` 14 (module load/link/register/lock, executable probing), `InterruptManagerForKernel` 5 (handler callbacks, syscall RA/query), `ModuleMgrForKernel` 4 (reboot phases, search by name), `sceSyscon_driver` 4 (clock/alarm registers), `SysMemForKernel` 3 (UID function dispatch, memmove-with-fill). Exports: `SysMemForKernel` 11 (memory-size handles, UID function lookup/call, API evaluation, size-lock memory), `(syslib)` 5 (module_start/stop/reboot), `InterruptManagerForKernel` 4 (sub-interrupt handler info, context hooks, unsupported handler), `LoadCoreForKernel` 4, `InitForKernel` 3, `sceUmd` 3 (wait/cancel drive stat), `ModuleMgrForKernel` 1, `IoFileMgrForKernel` 1 (FD debug info), `sceSyscon_driver` 1 (battery info)
- [ ] Implement the 1,148 pending export NIDs (VSH-internal module APIs; 661 are `scePaf`) with real semantics where public documentation exists; keep the rest honestly pending
- [ ] Replace documented `scePaf` placeholders (`scePaf_XXXXXXXX`, 270 imports + 661 exports) with real implementations where semantics are public; keep the rest honestly pending
- [ ] The 52 undocumented imports (`InterruptManagerForKernel`, `LoadCoreForKernel`, `ModuleMgrForKernel`, ...) and their export counterparts need empirical probing on hardware - do not invent behavior
- [ ] Expand the `sceVshHw` state model once more trace captures are available: Syscon clock/alarm register format and `BatteryGetInfo`, real battery percentage updates / AC plug events, memory block query/resize/joint/separate layouts, load-core module table, `sceKernelMemmoveWithFill` fill semantics and the `sceKernelMemory*Size` handle layouts
- [ ] Merge additional VSH session traces (Settings, browser, Music, Remote Play, sleep/wake, WLAN/USB/MS/UMD events) into the catalog analysis; keep each raw log local and commit only derived NID/name observations
- [ ] Promote the remaining stub-target aliases by extending `tools/vsh_trace_report.py` to flag `*_ok` targets automatically (it already detects inline lambdas and now reports per-library gaps)

### Regenerating these numbers
```bash
python tools/progress.py --write docs/dev/PROGRESS.md --write-svg docs/dev/progress-map.svg
python tools/vsh_trace_report.py --trace <path/to/vsh_trace.log> \
    --libdoc-dir <dir with PSPLibDoc_6.60.xml / PSPGoLibDoc_6.61.xml / ePSPVitaLibDoc_3.73.xml> \
    --markdown vsh_report.md --json vsh_report.json
```
PSPLibDoc XMLs are public metadata from `Spenon-dev/PSPLibDoc`; no Sony firmware or
assets are needed. Keep `vsh_trace.log` out of public commits.

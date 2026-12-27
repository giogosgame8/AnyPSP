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
  - Imports: 248 hardware-NID aliases onto existing handlers, 61 implemented directly as stateful handlers (`sceVshHw`), 663 pending catalog entries, 1,017 already covered
  - Exports: 346 aliases onto existing handlers, 1,148 pending catalog entries, 3,363 already covered
  - Pending imports: 608 libdoc placeholders, 52 undocumented, 3 named; pending exports: 1,148 (661 `scePaf` + VSH internal modules; 105 undocumented got synthetic `lib_XXXXXXXX` names)
  - Driver libraries export APIs under NIDs that are not `SHA-1(symbol_name)`; earlier catalogs keyed those names at the SHA-1 NID, so the trace-observed NIDs are now re-keyed (`vt_alias`) onto the handlers that already existed
- [x] Stateful VSH hardware/kernel driver layer (`core/libs/prx/sceVshHw/sce_vsh_hw.cpp`): 64 clean-room handlers registered at the trace-observed hardware NIDs
  - `sceSyscon_driver` (41): battery voltage/charge/temp/cycle/capacity, AC/USB/WLAN/Bluetooth/HR power state, hold/WLAN switches, callbacks, polling mode, voltage/tachyon controls (clock/alarm registers left as safe stubs - layout undocumented)
  - `SysMemForKernel` (23): UID objects + UID type inheritance (`CreateUID`, `CreateUIDtype*`, `DeleteUID`, `GetUIDname`, `RenameUID`, `IsKindOf`), partition heap allocation + free-size accounting, system status, replace-UMD/reboot/DDR flags, deterministic xorshift random value
- [x] Cooperative fibers on POSIX via `ucontext` (`getcontext`/`makecontext`/`swapcontext`), matching Win32 `CreateFiber`/`SwitchToFiber` interleaving (verified by the unit test on Linux CI); inline fallback remains for other platforms
- [x] `tools/progress.py` lambda blind spot fixed: the 4 inline-lambda handlers in `sce_kernel.cpp` are now named locals and counted
- [x] Registry footprint: 28,340 declared / 4,197 real / 3,163 safe stub / 20,980 pending (**14.81%** real)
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
- Imports: 124 libraries / 1,989 unique NIDs - **100.00%** registered (1,017 already covered + 61 stateful `sceVshHw` handlers + 248 aliases + 663 pending)
- Exports: 143 libraries / 4,857 unique NIDs - **100.00%** registered (3,363 already covered + 346 aliases + 1,148 pending)

Next opportunities, in priority order:
- [ ] Implement stateful handlers for the 663 pending imports. Largest groups: `scePaf` 270, `vsh` 49, `sceVshBridge` 43, `sceUmdMan_driver` 35, `sceMgr_driver` 32, `SysMemForKernel` 31, `sceAta_driver` 27, `sceMgVideo_driver` 24, `sceMSAudio_driver` 22, `sceVshCommonGui` 19, `sceVshCommonUtil` 19
- [ ] Upgrade the remaining **61 import aliases** that still resolve to `*_ok`-style safe stubs (`LoadCoreForKernel` 14, `SysMemForKernel` 13, `InterruptManagerForKernel` 9, `sceSyscon_driver` 6 [clock/alarm registers], `ModuleMgrForKernel` 4, `IoFileMgrForKernel` 3, `sceDdr_driver` 3, `sceI2c_driver` 3, `sceMeMemory_driver` 3, `sceUmd` 2, `sceMeCore_driver` 1) and the 125 stub-target export aliases (`sceSyscon_driver` 51, `SysMemForKernel` 36, `InterruptManagerForKernel` 9, ...) into stateful handlers: module tables, interrupt manager, heap/UID edge cases, power/clock
- [ ] Implement the 1,148 pending export NIDs (VSH-internal module APIs; 661 are `scePaf`) with real semantics where public documentation exists; keep the rest honestly pending
- [ ] Replace documented `scePaf` placeholders (`scePaf_XXXXXXXX`, 270 imports + 661 exports) with real implementations where semantics are public; keep the rest honestly pending
- [ ] The 52 undocumented imports (`InterruptManagerForKernel`, `LoadCoreForKernel`, `ModuleMgrForKernel`, ...) and their export counterparts need empirical probing on hardware - do not invent behavior
- [ ] Expand the `sceVshHw` state model once more trace captures are available: Syscon clock/alarm register format, real battery percentage updates, UID control-block pointers, memory block resize/joint/separate/query layouts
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

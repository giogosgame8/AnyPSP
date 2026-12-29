# AnyPSP Architecture

## Subsystems

1. **`core/libs/nid`**
   - Pure C++20 SHA-1 implementation for computing PSP NIDs (first 4 bytes of SHA-1, little-endian).
   - `NidRegistry` mapping `(library_name, nid)` → native HLE handler function pointer.

2. **`core/loader`**
   - Clean-room ELF32 little-endian MIPS parser.
   - Reads program headers (`PT_LOAD`), section headers, relocation sections (`SHT_REL` / `R_MIPS_*`), `sceModuleInfo` (`.rodata.sceModuleInfo`), `.lib.ent`, and `.lib.stub` import/export tables.

3. **`core/mips`**
   - Decodes MIPS Allegrex integer instructions (including Allegrex-specific `EXT`, `INS`, `WSBH`, `WSBW`, `CLO`, `CLZ`, `MIN`, `MAX`, `SEB`, `SEH`, `BITREV`, `MADD`, `MSUB`, branch-likely), single-precision FPU (`COP1`), and VFPU opcode metadata/prefix state.

4. **`core/recompiler`**
   - Discovers function boundaries from entry point, `jal` targets, relocations, and basic heuristics.
   - Emits clean, readable C++20 functions with uniform ABI:
     `void func_XXXXXXXX(anypsp::CpuContext* ctx);`
   - Handles MIPS delay slots explicitly (including branch-likely semantics).
   - Indirect branches/calls route through `anypsp::dispatch(ctx, addr)`.

5. **`core/runtime`**
   - `CpuContext`: 32 GPRs, HI/LO, PC, RA, FPRs, VFPU register file & prefix state, call stack snapshot.
   - `GuestMemory`: flat contiguous PSP address space supporting user RAM (`0x08000000–0x0A000000`), VRAM (`0x04000000`), scratchpad (`0x00010000`), and uncached mirror masking (`addr & 0x1FFFFFFF`).
   - `DispatchTable`: maps guest addresses to compiled native function pointers with fallback to the Allegrex interpreter (or fail-loud diagnostics under `--strict`).
   - `DiagnosticsReporter`: structured JSON run/crash report emitter.
   - `Scheduler`: cooperative thread metadata scaffold.
   - `Fiber`: a native stack per guest thread. `prx::run_guest_main()` (in `sceKernel`) runs the highest-priority ready thread until it blocks, exits or wakes a more important one.

6. **`core/launcher`** (Windows)
   - `library`: finds games, reads their titles and pictures, changes single lines of `anypsp.ini` and knows the commands that
     build and start a game. No window, so that it can be tested everywhere.
   - `BuildJob`: runs `anypsp-recomp` and CMake with low priority in the background.
   - `main.cpp`: the window, drawn with Direct2D. The gamepad code (`HostGamepad` in `core/runtime`) is shared with the games.

7. **`core/libs/prx`**
   - Native HLE modules registered by NID: `sceKernel`, `sceIo`, `sceDisplay`, `sceGe`, `sceCtrl`, `sceAudio`, `sceMedia`.
   - [Filesystem HLE](FILESYSTEM.md) describes the virtual devices and supported operations.
   - MD5 and SHA-1 utility exports support one-shot and incremental hashing.
     Their contexts live in guest memory and can be copied between updates.
     The standalone hash modules currently use the same context layout as
     `UtilsForUser`; that compatibility has not been verified on hardware.
   - SHA-256 one-shot hashing streams directly from validated guest memory.
     Adler-32 also reads guest buffers directly and supports incremental seeds.
   - MT19937 utility exports keep the index and state in the PSP SDK context
     layout in guest memory. Unit tests compare successive draws with the
     standard MT19937 sequence and exercise independent and copied contexts.
     The standalone module currently shares that layout.
   - SFMT19937 uses the upstream portable reference implementation for
     initialization, state refresh and array generation. The adapter assumes
     the reference layout of 624 words followed by the index. The PSP's exact
     layout and error codes still need hardware verification.
   - RTC RFC formatting accepts a UTC tick and a minute offset. The RFC3339
     parser handles numeric offsets and fractional seconds. DateTime parsing
     also accepts common RFC2822 dates. Unit tests cover date rollover and
     invalid dates.
   - `sceDeflt` inflates raw DEFLATE, zlib and gzip streams using the
     bundled zlib implementation. Header queries support gzip names and
     comments. The two GetInfo exports remain pending until their PSP
     structures are verified.

8. **`core/gpu`**
   - GE display-list parser (`NOP`, `VADDR`, `IADDR`, `BASE`, `PRIM`, `FINISH`, `END`, `CALL`, `RET`, `JUMP`, matrix/state setters).
   - Pluggable `GeBackend` interface with `NullGeBackend` and `RecordingGeBackend` ; `SoftwareGeBackend` works out the shapes and draws them on the CPU or hands them to a `ShapeDrawer` (Direct3D 11).

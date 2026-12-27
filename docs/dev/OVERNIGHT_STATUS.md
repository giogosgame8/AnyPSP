# Overnight checkpoint

## State at handoff

> **Update (2026-12-28):** the community-fork merge was completed and pushed —
> `origin/main` is at `1e02893` (CI green on Ubuntu and Windows), and the working
> tree was clean when this update was written. The post-merge audit re-run, the
> baseline-lock test, and the decision to defer the 28 cross-library gap wirings
> are recorded in the **Tenth milestone** section at the end of this document.

The last pushed baseline before the current commit was `91d81cb`. This checkpoint accompanies the `sceDeflt` GetInfo completion, the `sceKernelIsSubInterruptOccured` promotion, the promotion of the five remaining named pending trace-catalog entries, the runtime registry audit that found and fixed four broken `scePower_driver` aliases, the LoadCoreForKernel `*_ok` alias audit with three handler upgrades, the SysMemForKernel `sceKernelMemmoveWithFill` promotion (the first of the 14 stub-targeted SysMem aliases with a complete uofw definition), the bounded audit of all remaining stub-target alias groups (Seventh milestone: all evidence-blocked, verdicts recorded at registration sites), the PSPSDK export audit with three SHA-1-verified safe-stub promotions (Eighth milestone: 0/3,156 imports missing, 79 pending), and the name↔NID cross-reference audit (Ninth milestone: five 4-byte SHA-1 prefix-collision groups identified and resolved against firmware-trace evidence, all 55 Check-C SHA-1 mismatches provenance-verified via `registry.tsv`, one `scePaf` fread/fputc label fix). Inspect `git log -1`, `git status` and `git diff` for the exact checkout state before continuing.

The current uncommitted work implements `sceGzipGetInfo` and `sceZlibGetInfo` in `core/libs/prx/sceCrypto/sce_deflt.cpp`, replacing their `nullptr, false` pending registrations. Signatures were verified from public sources before implementation:

- `ksceGzipGetInfo(src, **extra, **name, **comment, *crc16, **data)` → 0 on success, < 0 on error (vitasdk/vita-headers `include/psp2kern/kernel/utils.h`, documenting the same Sony gzip utility API family; PSP `sceDeflt` itself has no public signature dump).
- `ksceZlibGetInfo(src, *cmf, *flg, *dictid, **data)` → 0 on success, < 0 on error (same header).
- The 5th+ argument convention was confirmed against the MIPS o32 psABI: the caller reserves a 16-byte argument-save area, so argument 5 is at `16($sp)` and argument 6 at `20($sp)` at the point of the call. `stack_arg()` in `sce_deflt.cpp` reads them via `ctx->r[29]` (guest sp). No existing HLE handler in the repo read stack arguments before this change; this is the first.
- Decompression checksum convention re-verified: PPSSPP's `sceDeflt` HLE writes CRC32 through the fourth argument for all three decompress variants; the current implementation already matches, so it was left unchanged (comment added). The Vita kernel's Adler-32 convention for its separate `ksceZlibDecompress` kernel API was documented but not applied.

Documented assumptions (no PSP public dump exists): every GetInfo out-pointer aims into the caller's source buffer; absent optional fields are zeroed; NULL out-pointers are skipped, not errors; nothing is written when the header is invalid or an out-pointer is bad; AnyPSP reports its internal `0x800001xx` codes instead of the public "< 0" convention. NIDs verified by SHA-1 little-endian prefix: `sceGzipGetInfo` = `0x8AA82C92`, `sceZlibGetInfo` = `0xAFE01FD3`, matching PPSSPP's NID table.

Also fixed gzip header parsing: the FHCRC field sits after FNAME/FCOMMENT, immediately before the compressed data (not at offset 10); the parser now records its offset for GetInfo.

Tests in `tests/unit/test_sce_deflt.cpp` gained a `call_stack` harness that places arguments 5/6 at `16($sp)`/`20($sp)` and covers: full-featured gzip header (extra/name/comment/header-CRC offsets), minimal gzip (absent fields zeroed), FDICT zlib header (big-endian dictid), bad source/out pointers, invalid headers, and NULL out-pointers.

## Second milestone: `sceKernelIsSubInterruptOccured` promoted from pending

First named pending VSH trace-catalog import promoted to a real handler: `sceKernelIsSubInterruptOccured` (kernel NID `0x4351DD4E`, user-mode counterpart `0xFC4374B8` already aliased by InterruptManager).

Public evidence (uofw, `src/kd/interruptman/interruptman.c` and `include/common/errors.h`): the call validates `intrNum` against the interrupt table bound (64 main / 68 sub entries) and returns `SCE_ERROR_KERNEL_INVALID_INTERRUPT` (0x80020065) on out-of-range; an out-of-range `subIntrNum` likewise errors; an unregistered handler or missing `cbIsOccured` callback returns `SCE_ERROR_KERNEL_HANDLER_NOTFOUND` (0x80020068); otherwise it returns the controller-reported occurrence state.

Emulator policy (documented deviation, not hardware-verified):

- The emulator simulates no interrupts, consistent with the existing `sceKernelIsInterruptOccurred` (0xF2F1E983) which always reports 0; `sceKernelRegisterSubIntrHandler` is a stateless success stub, so no sub-intr registration table exists and the handler-not-found / subIntrNum-bound paths cannot be modeled.
- Implemented: `intrNum < 0 || intrNum >= 68 || subIntrNum < 0` → 0x80020065; otherwise 0 ("not occurred"). Negative indices are rejected even though uofw only checks the upper bound — a negative index would be an out-of-bounds table read on real firmware; documented as a safe deviation.

Changes: `vh_intr_is_sub_occurred` plus registration in `core/libs/prx/sceVshHw/sce_vsh_hw.cpp`; the pending line removed from `core/libs/prx/sceVshTraceCatalog/sce_vsh_trace_catalog.cpp` (both files must be edited together because `register_handler` overwrites registry keys and the catalog registers after `register_sce_vsh_hw`); 6 new checks in the wave-2 block of `tests/unit/test_runtime_and_gpu.cpp` (valid 0 and 67/31, intrNum=68, intrNum=-1, subIntrNum=-1).

## Third milestone: the five remaining named pending entries promoted

All named pending entries in the trace catalog are now real handlers; only unnamed hex placeholders remain pending. Every NID was verified against uofw's per-library export files (`src/kd/modulemgr/exports.exp`, `src/kd/loadcore/exports.exp`, `src/kd/sysmem/exports.exp`) before implementation.

1. **ModuleMgrForKernel LoadModule family (3 NIDs)** — `sceKernelLoadModuleForKernel` (`0x939E4270`), `sceKernelLoadModuleBufferForKernel` (`0x4E62C48A`), `sceKernelLoadModuleForLoadExecVSHMs6` (`0xE8422026`). uofw (`loadModule.c`) validates the path/option arguments and returns a module UID or an error code; AnyPSP does not load guest modules, so these register the existing `mm_load` handler, which hands out synthetic incrementing module ids (>= 100) — the same convention as the ~20 sibling `LoadModule*` registrations already in `sce_kernel_wave_c.cpp`. Documented deviation: real firmware can fail these calls (bad path, intr context); the emulator always succeeds with a fake id.
2. **`sceKernelGetUsersystemLibWork` (`0xFE3CF2BC`, SysMemForKernel)** — uofw (`sysmem.c`) returns the address of the static `SceKernelUsersystemLibWork` work area (`&g_UsersystemLibWork`, never NULL) that the GE user library fills via `sceKernelSetUsersystemLibWork` (`0xA6848DF8`). The setter is not present in the trace catalog, so no user-library work is ever registered; the new `wc_usersys_work` handler models the area as a dedicated zeroed guest region at `0x08FF1000` (inside the 32 MiB emulated user RAM, clear of the existing synthetic regions `0x08F00000` intr stack, `0x08F80000`–`0x08FF0000` UID control blocks, `0x08FF0000` game info). The guest sees a valid pointer to an all-zero work struct — the state a console would be in when no user library registered a command list.
3. **`sceKernelUnlinkLibraryEntries` (`0x0295CFCE`, LoadCoreForKernel)** — uofw (`loadcore.c`) iterates the stub-entry table and unconditionally returns `SCE_ERROR_OK`. Promoted via `vt_alias` to the already-implemented unlink handler registered at the case-variant NID `0xDA1B09AA` (`sceKernelUnLinkLibraryEntries`, `lc_ok` in `sce_kernel_hw_drivers.cpp`), matching the existing LinkLibraryEntries alias pattern. Behaviorally exact: both return 0.

Catalog bookkeeping: five pending lines deleted, one alias added; section counts updated (imports aliased 207→208 with `lc_ok` counted in the safe/offline-stub bucket, imports pending 663→660, exports pending 1147→1145; total pending registrations 1810→1805). The orphaned `// ModuleMgrForKernel` header in the exports-pending block was removed.

Tests: the stale `lc_pending` "not implemented" assertion in section 6 of `tests/unit/test_runtime_and_gpu.cpp` was removed and replaced by a new Wave 5 block (+19 checks, net +17) covering the three LoadModule ids (implemented, monotonic synthetic ids), the work-area pointer (equals `0x08FF1000`, 16 zeroed bytes) and the unlink alias (implemented, returns 0).

Follow-up observation (not changed): `0xEF2EE8C1` is registered in `sce_kernel_wave_c.cpp` as `sceKernelGetUserSystemLibWork` (different name casing, different NID) → `wc_ok` (returns 0). It is not a uofw SysMemForKernel export, so its origin is unverified; if it is the same function as `0xFE3CF2BC`, returning 0 instead of a pointer is a latent inconsistency worth auditing.

## Fourth milestone: runtime registry audit and four broken-alias fixes

While starting the ROADMAP `*_ok`-style stub-target upgrade task, the first step was verifying alias integrity against the *real* registry rather than static source scans (static analysis proved unreliable: table-driven registrations, runtime SHA-1 NIDs via `register_by_name`, and linker COMDAT folding of identical stub functions all defeat regex analysis).

New tool: `tools/nid_alias_audit.cpp` (built as `anypsp-nid-alias-audit` under the same `ANYPSP_BUILD_NID_AUDIT` CMake gate as `anypsp-nid-dump`; the existing nid-dump output format is untouched because `tools/audit_pspsdk_exports.py` parses it). It dumps every registry entry plus its handler address. Any `implemented=true` entry whose handler address equals the pending-stub address is a broken alias: `vt_pending_stub`, the `lookup_user_handler` fallback lambda and the other module stubs are all identical `ctx->r[2] = 0x8002013C` functions, so the linker folds them into one address shared by 21,074 pending entries.

Audit result on the pre-fix build: of 28,409 registry entries (7,330 implemented), exactly **4 broken aliases**, all `scePower_driver`: `scePowerSetClockFrequency300` (`0x545A7F3C`), `scePowerSetClockFrequency280` (`0xA4E93389`), `scePowerSetClockFrequency350` (`0xEBD177D6`) and `scePowerCheckWlanCoexistenceClock` (`0x693F6CF0`). Root cause: those `sce_kernel_aliases.cpp` lines resolve their target via `lookup_user_handler(reg, "scePower", <name>)`, which looks up the SHA-1 NID — but `sce_core_extras.cpp` registers these APIs under their *driver* NIDs (e.g. `0x545A7F3C`, not the SHA-1 `0xA97FD079`), so the lookup missed and silently fell back to the `0x8002013C` stub despite `implemented=true`.

Fix: `lookup_user_handler` now falls back to a name scan over implemented entries in the same library before giving up. All four driver entries now point at the same `ce_ok` handler as their user-mode counterparts (returns 0). Deliberately *not* upgraded to real clock-setting behavior: the 280/300/350 MHz semantics are unverifiable from public sources and the in-tree convention for these NIDs is a safe stub; changing behavior would exceed the wiring fix. Open question recorded in a code comment: `scePowerCheckWlanCoexistenceClock` has conflicting in-tree NIDs (`0x693F6CF0` in the alias file vs `0xA85880D0` in core extras; SHA-1 would be `0x5454107E` — none verified).

Tests: regression block in `tests/unit/test_runtime_and_gpu.cpp` (+16 checks): each of the four driver NIDs must be implemented, share its handler with the corresponding user-mode entry, and return 0 (the pending stub returns `0x8002013C`, so the old broken state fails these checks).

Verification: Release build OK; `build/Release/anypsp_unit_tests.exe` passed 2,023 checks / 0 failures; `ctest --test-dir build -C Release --output-on-failure` passed 7/7 (117 s); re-running the alias audit shows **0 broken aliases**. Coverage counts are unchanged (these entries were already `implemented=true`; only the handler identity was wrong), so `PROGRESS.md` was not regenerated. Changed files: `core/libs/prx/sceKernelAliases/sce_kernel_aliases.cpp`, `tests/unit/test_runtime_and_gpu.cpp`, new `tools/nid_alias_audit.cpp`, `CMakeLists.txt`, `docs/dev/OVERNIGHT_STATUS.md`. Nothing committed or pushed.

## Fifth milestone: LoadCoreForKernel `*_ok` alias audit and three upgrades

Started the ROADMAP `*_ok`-style stub-target upgrade task with the LoadCoreForKernel import sub-group. A catalog scan (`%TEMP%\opencode\lc_alias_scope.py`) found **34 LoadCoreForKernel import aliases, of which 19 resolve to `lc_ok`** (the ROADMAP's "14" predates the current catalog state). Every function was checked against the uofw evidence set (`loadcore.c`, `module.c`):

**Upgraded to real handlers (3)** — registered in `sce_kernel_hw_drivers.cpp` at the canonical NIDs, so the trace-catalog case-variant aliases pick them up automatically:

1. **`sceKernelLoadCoreLock`** (canonical `0x4440853B`, trace `0x1999032F`) — uofw: `return loadCoreCpuSuspendIntr()`. Modelled with a load-core-local interrupt flag (1 = enabled): returns the previous state and clears it, following the existing `intr_suspend` convention in `sce_kernel_wave_c.cpp`. Deviation: the flag is *not* shared with the InterruptManagerForKernel interrupt state (no evidence they are the same mechanism).
2. **`sceKernelLoadCoreUnlock`** (canonical `0xFA3101A4`, trace `0xB6C037EA`) — uofw: `loadCoreCpuResumeIntr(intrState)` (void). Restores `r[4]` into the flag; `r[2] = 0` kept for handler-convention uniformity.
3. **`sceKernelQueryLoadCoreCB`** (canonical `0xC99DD47A`, trace `0x696594C8`) — uofw: returns `&g_loadCore`, the static load-core control block. Modelled as a dedicated zeroed guest region at **`0x08FF2000`** (all-zero control block = nothing registered, no unlinked stub libs, no syscall table — accurate for AnyPSP, which loads no guest modules). Region follows `kGameInfoAddress` (`0x08FF0000`) and `kUsersysLibWorkAddr` (`0x08FF1000`); verified unused.

**Verified exactly correct (1):** `sceKernelMaskLibraryEntries` (`0xA8E2D53D` / `0x1915737F`) — uofw returns `SCE_ERROR_OK` unconditionally; `lc_ok` is behaviourally exact. Left as is.

**Behaviourally exact in AnyPSP (1):** `sceKernelReleaseLibrary` (`0x0B464512` / `0xCB636A90`) — uofw: `FoundLibrary` by entry-table pointer; not-found → `SCE_ERROR_OK`; found → `ReleaseLibEntCB` (unlink weak stubs, patch guest code, free CB; `LIBRARY_IN_USE` if non-weak stubs remain linked). AnyPSP never registers resident libraries, so only the not-found path is reachable and `lc_ok` is already exact.

**Kept as documented safe stubs (14)** — each verified against uofw, with the blocker recorded:

- *Resident-library registry family* — `sceKernelRegisterLibrary` (`0x99A695F0`/`0x48AF96A9`), `sceKernelRegisterLibraryForUser` (`0x5873A31F`/`0x2C60CCB8`), `sceKernelLinkLibraryEntries` (`0x0E760DBA`/`0x8EAE9534`), `...ForUser` (`0x0DE1F600`/`0x6ECFFFBA`), `...WithModule` (`0xC0913394`/`0xA481E30E`): uofw `doRegisterLibrary`/`doLinkLibraryEntries` do libName-hash registry management, version negotiation (weak-export replacement, `LIB_REGISTRATION_NOT_NEEDED` → OK, privilege mismatch → `LIBRARY_ALREADY_EXISTS`), syscall-table allocation and guest-code stub patching. Blocked: the uofw evidence set contains no `SceResidentLibraryEntryTable`/`SceStubLibraryEntryTable` byte offsets (field *names* are visible in the `loadCoreKernelLib` initializer but offsets/packing are not) and no `SCE_ERROR_KERNEL_*`/`SCE_LIB_*` values; parsing guest memory would be guesswork, and guest-code patching is out of scope.
- *Module-table family* — `sceKernelRegisterModule` (`0xAE7C6E76`/`0xBF2E388C`; uofw `module.c`: secId assignment + append to `registeredMods`, returns OK) and `sceKernelAssignModule` (`0x8D8A8ACE`/`0xF3DD4808`; dedup/exclusive-load/devkit-version/MD5-blacklist validation): both operate on guest `SceModule`/`SceLoadCoreExecFileInfo` structs whose layout is unknown; AnyPSP's module table is host-side (`g_lc_mods`) and fed by the synthetic `AllocModule`/`CreateModule` path.
- *Module-load internals* — `sceKernelCheckPspConfig` (`0xACE23476`/`0xFC47F93A`; magic check + decrypt + size), `sceKernelLoadRebootBin` (`0xEC20C661`/`0xB27CC244`; partition-range check + decrypt + jump), `sceKernelLoadModuleBootLoadCore` (`0x5248A98F`/`0x493EE781`; full boot-module load with gzip buffer), `sceKernelCheckExecFile`/`sceKernelProbeExecutableObject`/`sceKernelLoadExecutableObject` (`0x7BE1421C`/`0xBF983EF2`/`0x7068E6BA` + trace variants; definitions absent from the evidence set, only syscall-table references): decryption/ELF/exec internals that AnyPSP fundamentally does not emulate.

Tests: new block in `tests/unit/test_runtime_and_gpu.cpp` (+12 checks, total 2,035): trace and canonical NIDs share handlers; lock/unlock interrupt-state round trip (forced-enabled start for determinism); `QueryLoadCoreCB` returns `0x08FF2000` with 16 zeroed bytes. Verification: Release build OK; unit tests 2,035/0; ctest 7/7 (129 s); alias audit still 0 broken. Changed files: `core/libs/prx/sceKernelHwDrivers/sce_kernel_hw_drivers.cpp`, `tests/unit/test_runtime_and_gpu.cpp`, `docs/dev/OVERNIGHT_STATUS.md`. Catalog counts unchanged (aliases already existed; only handler quality improved), so `PROGRESS.md` was not regenerated. Nothing committed or pushed.

## Sixth milestone: SysMemForKernel `*_ok` scoping and the `sceKernelMemmoveWithFill` promotion

A full-catalog scan (`%TEMP%\opencode\ok_alias_all.py`, output `ok_alias_all.txt`) found **92 stub-targeted import aliases** across 10 libraries, correcting the ROADMAP's stale sub-counts: InterruptManagerForKernel 9, ModuleMgrForKernel 5, sceSyscon_driver 5, SysMemForKernel 14, sceSysreg_driver 27, (syslib) 5, InitForKernel 3, IoFileMgrForKernel 1, SystemCtrlForUser 7, LoadCoreForKernel 16 (post-Fifth-milestone residue: the 14 documented safe stubs plus the 2 verified-exact entries).

SysMemForKernel evidence audit (uofw `sysmem_memory.c`, `sysmem_sysmem.c`, `sysmem_partition.c`, `sysmem_misc.c`, `sysmem_sysclib.c`, `sysmem_exports.exp`): only 2 of the 14 aliases have real definitions in the evidence set — `sceKernelMemmoveWithFill` (`sysmem_memory.c:1934`) and `sceKernelSizeLockMemoryBlock` (`sysmem_memory.c:1029`). The other 12 appear only as call sites or export NIDs:

- *UID dispatch* (`sceKernelLookupUIDFunction`, `sceKernelCallUIDFunction`, `sceKernelCallUIDObjFunction`, `sceKernelCallUIDObjCommonFunction`): call sites only (`sceKernelCallUIDObjCommonFunction(uid, uidWithFunc, funcId, ap)`); blocked on the UID-CB/UID-type function-table layout.
- *Partition sizing* (`sceKernelMemoryOpenSize`, `MemoryCloseSize`, `MemoryExtendSize`, `MemoryShrinkSize`): export NIDs only; blocked on the partition/segment allocator model.
- *API evaluation* (`sceKernelApiEvaluationInit`, `ApiEvaluationReport`, `RegisterApiEvaluation`, `ApiEvaliationAddData`): export NIDs only; no definitions in the evidence set.
- `sceKernelSizeLockMemoryBlock`: uofw needs the `g_MemBlockType` UID lookup plus a partition segment table (`seg->sizeLocked = 1`); AnyPSP has no partition model and no `SCE_ERROR_KERNEL_*` values in evidence → keep `wc_ok`, documented.

**Implemented: `sceKernelMemmoveWithFill`** (canonical `0x0D1D8AC8`, trace `0x9B20ACEF` — the trace NID is confirmed as the true export NID by `sysmem_exports.exp`). The prior `wc_ok` returned 0 from a *pointer-returning* function, so guests using the return value got NULL — a real bug class. New handler `sm_memmove_fill` in `core/libs/prx/sceKernelWaveC/sce_kernel_wave_c.cpp` reproduces the uofw structure (`sysmem_memory.c:1934`): copy `size` bytes src→dst (memmove semantics), then scrub `[src, src+size)` with `fill & 0xFF`, returning `dst`, unless one of five short-circuits applies: (1) `(dst & 0x1FFFFFFF) == (src & 0x1FFFFFFF)` → full no-op; (2) `dist & 3 != 0`; (3) `(0x2C >> ((dst >> 29) & 7)) & 1` (never fires for the AnyPSP guest bands `0x08xxxxxx`/`0x88xxxxxx`); (4) `dist + 63 < 126`; (5) `dstAlign >= size` — conditions 2–5 do a plain copy without scrubbing. NULL/zero-size guards follow the repo convention (`sm_memmove`, `sceKernelMemcpy`).

Three deliberate, documented deviations from the decompiled source (all in the handler comment):

- **`dstAlign` reconstruction.** uofw's `dstAlign = ((dst / 64) * 64) - dst` is a decompiler artifact: for unaligned `dst` it wraps to a huge value and the later head-chunk `memmove(dst, src, dstAlign)` would be nonsense. Reconstructed as `(64 - (dst & 63)) & 63` (bytes to the next 64-byte boundary), consistent with every downstream use (`dstAlign == 0` iff `dst` is 64B-aligned; head chunk = `dstAlign` bytes; middle chunk = `size - dstAlign - dstEndAlign`).
- **Overlap normalisation.** uofw's interleaved forward/backward chunk loops leave shifted data inside the source region; AnyPSP normalises to "dst receives the memmove result, then the source region is fully scrubbed" via a read-then-write temporary (overlap-safe both directions). Non-overlapping callers — the real use case — are bit-identical to uofw.
- **Guard convention.** uofw would fault on NULL/size-0 arguments; AnyPSP returns `dst` unchanged instead, matching `sm_memmove`/`sceKernelMemcpy`.

Tests: new block in `tests/unit/test_runtime_and_gpu.cpp` (+12 checks, total 2,047): trace ≡ canonical handler; aligned copy+scrub (scratch region `0x08800000`, verified `r[2] == dst`, dst received source bytes, source scrubbed with `r[7] & 0xFF`); short-circuit-1 no-op (dst==src leaves data untouched); short-circuit-4 `dist = 40 < 63` copy-only (source untouched, dst received the copy); overlap-on-aligned-path normalisation (non-overlapping dst tail holds the shifted copy, source fully scrubbed). Verification: Release build OK; unit tests **2,047/0**; ctest 7/7 (129 s); registry audit 28,409 entries / 7,330 implemented / **0 broken aliases**. Changed files: `core/libs/prx/sceKernelWaveC/sce_kernel_wave_c.cpp` (handler + registration swap + stub-audit comment), `tests/unit/test_runtime_and_gpu.cpp`, `docs/dev/OVERNIGHT_STATUS.md`. Coverage counts unchanged (the entry was already `implemented=true`; only handler quality improved, and `progress.py` classifies by the registration flag, not the handler name), so `PROGRESS.md` was not regenerated. Nothing committed or pushed.

**Kept as documented safe stubs (13)** — blocker per function, recorded in the registration-site comment in `sce_kernel_wave_c.cpp`: UID dispatch x4 (`LookupUIDFunction`/`CallUIDFunction`/`CallUIDObjFunction`/`CallUIDObjCommonFunction` — no uofw definition, needs the UID-CB/type function-table layout); partition sizing x5 (`MemoryOpen/Close/Extend/ShrinkSize` + `SizeLockMemoryBlock` — needs the partition/segment allocator model and `SCE_ERROR_KERNEL_*` values; `SizeLockMemoryBlock`'s uofw needs the `g_MemBlockType` UID lookup plus a segment table `seg->sizeLocked = 1`, and AnyPSP has no partition model); API evaluation x4 (`ApiEvaluationInit`/`Report`, `RegisterApiEvaluation`, `ApiEvaliationAddData` — no uofw definition).


## Seventh milestone: bounded audit of the remaining stub-target aliases — all evidence-blocked

The 92 stub-targeted import aliases found by the Sixth-milestone scan were scoped group by group against the uofw evidence set and the open-source PSPSDK checkout (`work/pspsdk`, BSD-3-Clause; the same legitimate evidence lineage as the milestone-1 vita-headers). Verdicts — **every group evidence-blocked, no behavior changes**:

- **InterruptManagerForKernel (9)**: no interrupt-manager bodies in the uofw set; `pspintrman_kernel.h` only documents the `QuerySystemCall` sign convention, usable only with a syscall table AnyPSP does not expose to guests.
- **ModuleMgrForKernel (5)**: export NIDs confirmed by `modulemgr_exports.exp` (SearchModuleByName `0xD86DD11B`, SearchModuleByAddress `0x12F99392`, RebootBeforeForKernel `0x5FC3B3DA`, RebootPhaseForKernel `0x9B7102E2`, RebootBeforeForUser `0xCC873DFA`) but zero bodies; `module.c` only carries the per-module `moduleRebootBefore`/`moduleRebootPhase` pointers at `0x727C`/`0x7280`. Search-by-name/address would also need a module registry that `mm_load`'s synthetic UIDs do not populate.
- **sceSyscon_driver (5)**: WriteClock/ReadClock/WriteAlarm/ReadAlarm/BatteryGetInfo — no uofw body, not declared in `pspsyscon.h`, RTC register format and BatteryGetInfo record layout undocumented.
- **InitForKernel (3)**: ShowIntrHandlerInfo/ShowIntrMaskTime/StartIntrLogging — interrupt-debug logging functions absent from `pspinit.h`, which declares a different InitForKernel surface (already real handlers here).
- **IoFileMgrForKernel (1)**: `sceIoGetFdDebugInfo` — no body, no public declaration of the fd-debug record layout.
- **(syslib) (5)**: module_start/stop/bootstart/reboot_before/reboot_phase — export NIDs only; dispatch needs a per-module lifecycle model AnyPSP lacks.
- **SystemCtrlForUser (7)**: custom-firmware `sctrl*` syscalls — out of scope. **sceSysreg_driver (27)**: register-level — needs evidence.

Dated audit comments recorded at all six registration sites (`sce_kernel_wave_c.cpp` ×3, `sce_sysreg.cpp`, `sce_sysclib.cpp`, `sce_wave_h.cpp`) following the Sixth-milestone convention. Comment-only: no flag flips, no test changes; verification identical to the Sixth-milestone baseline (Release build OK, unit tests 2,047/0, ctest 7/7, registry audit 0 broken aliases); `PROGRESS.md` not regenerated.

**Conclusion**: the ROADMAP `*_ok`-style stub-target upgrade task is complete. Every remaining sub-group needs uofw bodies, hardware probing, or register/struct-format documentation; per ROADMAP line 61 the documented safe stubs stay.

## Eighth milestone: PSPSDK export audit and three SHA-1-verified promotions

Continuing work that is not evidence-blocked: ran `tools/audit_pspsdk_exports.py` against the full PSPSDK checkout (114 `.S` stub files, 102 with `IMPORT_FUNC` declarations). Result: PSPSDK declares **3,156 function imports across 24 libraries; 0 missing** from the registry; 3,074 implemented, **82 pending**. The 82 pending were triaged:

- **5 named `sceMpeg` functions** (`sceMpegAvcDecode`, `sceMpegGetAvcAu`, `sceMpegGetAtracAu`, `sceMpegGetAvcNalAu`, `sceMpegAtracDecode`): real handlers exist in `sce_media.cpp` but are honestly registered `implemented=false` (return `kMpegAvcDecodeFatal`/`kMpegNoData`) because no demuxer/codec exists. Flipping the flags would be a false claim; the media gap stands.
- **77 hex placeholders**: NIDs the PSPSDK itself stubs without names. Hypothesis verified: user-mode library NIDs are the little-endian first four bytes of SHA-1(symbol) — confirmed 5/5 on named `sceMpeg` imports (e.g. `sceMpegInit` = `0x682A619B`). Hashing every public PSPSDK header declaration of the four user-mode libraries with placeholders (`pspimpose.h` 8, `psphttp.h` 47, `pspvaudio.h` 5, `pspaudiocodec.h` 5): **zero matches** — these imports are functions removed/renamed in the public SDK, and driver-library NIDs are not hash-based anyway. PSPLibDoc (public metadata) could resolve names but not behavior → stay safe stubs per ROADMAP line 61.
- **3 SHA-1-verified promotions** (the only unblocked subset):
  1. `scePaf` `0x503BA324` = SHA-1(`sce_paf_private_fread`) — exactly the PSPSDK placeholder import `scePaf_503BA324`; the same stub file imports the name at `0x07A5F495` (`sce_paf_wave_i.cpp`, `paf_ok` safe stub). Wired to that same handler.
  2. `scePower_driver` `0x2B51FE2F` = SHA-1(`scePowerGetWlanActivity`) and 3. `0x2875994B` = SHA-1(`scePowerRequestSuspendTouchAndGo`) — PSPSDK imports both NIDs from `scePower` under those names and from `scePower_driver` under placeholder names (the driver re-export pattern of the milestone-4 clock-frequency variants). Wired to the same `ce_ok` safe stubs as the user-mode entries.

Implementation: three alias lines in `sce_kernel_aliases.cpp` (registered last); the three superseded pending lines were removed from `sce_pspsdk_extended.cpp` (milestone-3 bookkeeping convention). Trap avoided and documented: `lookup_user_handler` returns any non-null handler *including pending stubs*, and SHA-1(`sce_paf_private_fread`) hits the pending catalog entry at `0x503BA324` itself — removing the pending line first makes the name-scan fallback resolve to `paf_ok`. The promotions are safe-stub wiring (return 0), not behavior claims; the underlying functions remain unverified against hardware.

Tests: +12 checks (3 cases × implemented / handler-identity / returns-0), total **2,059/0**. Verification: Release build OK; ctest 7/7 (129 s); registry audit 28,409 entries / **7,333 implemented** / 0 broken aliases; PSPSDK audit now 3,077 implemented / **79 pending** / 0 missing. `PROGRESS.md` regenerated: **4,210 real / 3,163 offline stubs / 21,079 pending** (14.80%). Changed files: `core/libs/prx/sceKernelAliases/sce_kernel_aliases.cpp`, `core/libs/prx/scePspsdkExtended/sce_pspsdk_extended.cpp`, `tests/unit/test_runtime_and_gpu.cpp`, `docs/dev/PROGRESS.md`, `docs/dev/progress-map.svg`, `docs/dev/OVERNIGHT_STATUS.md`. Nothing committed or pushed.

**Residual 79-pending verdict**: 5 honest `sceMpeg` media-gap stubs + 74 unresolved hex placeholders (10 user-mode verified unresolvable via SHA-1; 64 driver-library imports without public names). All remain documented safe stubs.

## Ninth milestone: name↔NID cross-reference audit — prefix collisions, provenance, one label fix

A three-way cross-reference of (1) the runtime registry dump (28,409 entries), (2) the PSPSDK `.S` `IMPORT_FUNC` triples (3,156 imports) and (3) SHA-1 little-endian-first-4 predictions for user-mode libraries, using `psp_niddb_verified.xml`, `registry.tsv` and `obfuscation_pairs.csv`/`obfuscations.csv` (firmware-trace observations, e.g. `mediaman.prx` 6.39→6.60 "NEW" NIDs) as evidence sources. Scripts: `%TEMP%\opencode\crossref_nids.py`, `crossref_classify.py`, `crossref_detail.py`, `collision_scan.py`, `prov_check.py`.

**Check A — 498 dual-alias hits: all benign.** Every hit is the same name registered at both its SDK SHA-1 NID and its firmware NID (the registry deliberately covers both for kernel libraries). 0 conflicts, 0 missing.

**Check B — 5 real hits, all resolved:**

- SysclibForKernel `___umoddi3`/`__udivdi3`/`__udivmoddi4`: PSPSDK literally imports the namespace-prefixed names at the same NIDs AnyPSP uses for `__umoddi3`/`__udivdi3`/`__udivmoddi4` — naming difference only, NIDs match. Benign.
- `sceHprmUnregitserCallback` typo: PSPSDK's NID `0x444ED0B7` is SHA-1 of the *misspelled* symbol; `psp_niddb_verified.xml` lists the typo'd name at that NID, and AnyPSP dispatches by NID in both `sceHprm` (`sce_wave_h.cpp`) and `sceHprm_driver` (`wh_ok`). The typo is cosmetic in name strings only; `lookup_user_handler` resolves by (library, NID) so nothing breaks. Benign.
- KDebugForKernel `0xD636B827` (`sceKernelDipswAll` vs `sceKernelRemoveByDebugSection`): resolved by the collision scan below — a genuine 4-byte SHA-1 prefix collision, not a binding error.

**Systematic SHA-1 prefix-collision scan** (`collision_scan.py`): hashing all 5,440 distinct real names (registry + PSPSDK) found **5 collision groups** where two different names share the same 32-bit LE-first-4 prefix — consistent with the birthday bound for ~5k names. Full-digest comparison proves prefix collisions, not full SHA-1 collisions (e.g. `0xD636B827`: `sceKernelDipswAll` = `27b836d659ff…`, `sceKernelRemoveByDebugSection` = `27b836d61f37…`). Per group:

| NID | Name A | Name B | Resolution |
|---|---|---|---|
| `0x35B7662E` | scePowerGetSectionDescriptionEntry | scePowerLimitScBusClock | registry.tsv splits: LimitScBusClock at trace NID `0xEEFB2ACF` (`sce_wave_g.cpp`); DB lists LimitScBusClock at the collision NID |
| `0x3951AF53` | scePowerEncodeUBattery | scePowerWaitRequestCompletion | registry.tsv splits: WaitRequestCompletion at trace NID `0x3300D85A` (wave-4); DB lists WaitRequestCompletion at the collision NID |
| `0x7C8A5503` | sceSysconGetScvCode | sceSysconSetGSensorCarib | registry.tsv splits: SetGSensorCarib at `0x93A3B23E` (`sce_kernel_wave_c.cpp`); DB lists GetScvCode at the collision NID |
| `0xB7251823` | sceKernelAcceptMbogoSig | sceKernelDeci2pReferOperations | registry.tsv splits: AcceptMbogoSig at `0xCD8423A2` (`sce_kernel_hw_drivers.cpp`), Deci2p at `0xF339073C` (trace-catalog alias of `0xB7251823`); DB lists both names at `0xB7251823` |
| `0xD636B827` | sceKernelDipswAll | sceKernelRemoveByDebugSection | DB itself lists **both** names at this NID; PSPSDK's `sceKDebugForKernel.S` imports RemoveByDebugSection here; registry binds DipswAll (real handler returning `g_dipsw` low/high, not a noop) |

Driver/kernel-library NIDs are firmware-assigned, so the registry.tsv trace NIDs are the authoritative provenance and the registry's split bindings stand; the DB's dual-name entries corroborate the collisions. All handlers in these groups are safe stubs (the one exception, DipswAll, is a real handler), so the ambiguity is label-level only — **no rewiring** (choosing between colliding names would be speculation). Recorded as documented open questions.

**Check C — 55 SHA-1 mismatches, provenance fully resolved:** all 55 NIDs (sceUmd ×33, scePower ×4 clock variants, sceHprm ×1 typo NID, sceImpose ×1, sceUtility_netparam_internal ×3, SysMemUserForUser ×13) are present in `registry.tsv` **with matching names** — firmware-trace-observed NIDs from `.prx` obfuscation analysis (e.g. `sceUmdCheckMedium`: PSPSDK SHA-1 `0x46EBB729` vs trace-observed `0xA9B5B972`; the registry dual-covers both). The wave-4 `sce_vsh_hw.cpp:1391-1394` and `sce_umd_nand.cpp` non-SHA-1 NIDs are therefore evidence-based, not invented; PSPSDK simply imports the same names under different (SHA-1-derived) NIDs. No changes needed.

**One label fix — `scePaf` fread/fputc (the Eighth-milestone "discrepancy" resolved):** `psp_niddb_verified.xml` lists `0x07A5F495` = `sce_paf_private_fputc` and `0x503BA324` = `sce_paf_private_fread`; SHA-1 confirms both (`SHA-1(sce_paf_private_fputc)` = `0x07A5F495`, `SHA-1(sce_paf_private_fread)` = `0x503BA324`). PSPSDK's `vsh/scePaf.S` mislabels `0x07A5F495` as fread (name typo; the NID is correct). Fixed: `sce_paf_wave_i.cpp` now registers `sce_paf_private_fputc` at `0x07A5F495`, and the `sce_kernel_aliases.cpp` promotion looks up the fputc name (SHA-1 hits the wave-I entry directly) and wires `0x503BA324` → `sce_paf_private_fread` → the same `paf_ok` handler. The Eighth-milestone open question is closed: not a true NID conflict, a PSPSDK name typo.

**Closed open questions from earlier milestones:**

- `sce_power.cpp` typo'd `register_by_name("scePower", "scePowerUnregitserCallback")` → NID `0xDB9D28DD`: the verified DB lists **both** spellings as separate NIDs (`0xDB9D28DD` typo'd, `0xDFA8BAF8` correct) — firmware itself carries both exports (same pattern as sceHprm). The registry covers both; benign, no change.
- `scePowerCheckWlanCoexistenceClock` NID conflict (`0x693F6CF0` vs `0xA85880D0`): `registry.tsv` lists **both** as trace-observed NIDs for the name (driver and user library); neither is the SHA-1 `0x5454107E`. Dual trace-backed coverage, both wired to `ce_ok`; benign, stays documented.
- `0xEF2EE8C1` `sceKernelGetUserSystemLibWork` casing: `registry.tsv` lists it (capital-S spelling) under SysMemForKernel as an observed NID, distinct from uofw's `sceKernelGetUsersystemLibWork` (`0xFE3CF2BC`, lowercase-s). Both entries now have evidence backing; the inconsistency is a documented spelling variant, not an unverified NID.

**Remaining documented ambiguity (no change):** `sceImpose` `0x8C943191` — the verified DB and SHA-1 give `sceImposeGetBatteryIconStatus`, while `registry.tsv` and PSPSDK give `sceImposeBatteryIconStatus` (Get-prefix difference). Two evidence sources vs one; the registry binding (trace-backed) stands and the driver alias resolves correctly via SHA-1 either way. Label-level only.

Tests: +4 assertions locking the corrected scePaf labels (`2,063/0`). Verification: Release build OK; ctest 7/7 (133 s); registry audit 28,409 entries / 7,333 implemented / 0 broken aliases; PSPSDK audit 3,156 imports / 3,077 implemented / 79 pending / 0 missing (scePaf row unchanged: the audit matches by (library, NID), and both NIDs stay implemented). Coverage counts unchanged (`progress.py` classifies by registration flag and stub-file table, not display names), so `PROGRESS.md` was **not** regenerated. Changed files: `core/libs/prx/scePafWaveI/sce_paf_wave_i.cpp`, `core/libs/prx/sceKernelAliases/sce_kernel_aliases.cpp`, `tests/unit/test_runtime_and_gpu.cpp`, `docs/dev/OVERNIGHT_STATUS.md`. Nothing committed or pushed.


## Coverage

The regenerated report (`py tools/progress.py --write docs/dev/PROGRESS.md --write-svg docs/dev/progress-map.svg`) shows 4,210 real registrations out of 28,452 declarations, 3,163 offline stubs and 21,079 pending entries (14.80%; was 4,207 / 21,082 before the Eighth-milestone promotions, 4,202 / 21,087 before the five trace-catalog promotions). `sceDeflt` is 12/12 real (100%); `music_browser` remains 0/203. These counts come from source scanning and do not certify PSP hardware behavior.

## Verification

- Release build with `cmake --build build --config Release --parallel 4` succeeded.
- `build/Release/anypsp_unit_tests.exe` passed **2,063 checks, 0 failures** (2,007 at the pre-audit baseline; +16 scePower broken-alias regression checks in the Fourth milestone; +12 LoadCoreForKernel checks in the Fifth milestone; +12 SysMemForKernel `MemmoveWithFill` checks in the Sixth milestone; +12 PSPSDK-audit promotion checks in the Eighth milestone; +4 scePaf fread/fputc label checks in the Ninth milestone).
- `ctest --test-dir build -C Release --output-on-failure` passed all 7 tests (133 s), including integration and the progress and music-browser checks.
- Runtime alias audit (`build/Release/anypsp-nid-alias-audit.exe`, via `%TEMP%\opencode\audit_registry.py`): 28,409 registry entries, 7,333 implemented, **0 broken aliases** (the four broken `scePower_driver` aliases found by the audit are fixed; see Fourth milestone).
- PSPSDK export audit (`py tools/audit_pspsdk_exports.py --sdk-src work/pspsdk/src --registry-exe build/Release/anypsp-nid-dump.exe`): 3,156 imports, 3,077 implemented, 79 pending, **0 missing** (see Eighth milestone; the Ninth-milestone scePaf label fix does not change any classification — the audit matches by (library, NID)).
- Name↔NID cross-reference audit (Ninth milestone): Check A 498 dual-alias hits all benign; Check B 5 hits resolved (3 sysclib naming, sceHprm typo cosmetic, KDebug `0xD636B827` = SHA-1 prefix collision); systematic collision scan over 5,440 names found 5 four-byte-prefix collision groups, all resolved against `registry.tsv`/`psp_niddb_verified.xml` trace evidence with no rewiring; Check C 55 SHA-1 mismatches all provenance-verified as firmware-trace-observed NIDs present in `registry.tsv` with matching names.
- Uncommitted state: 18 modified/new files (17 modified + `tools/nid_alias_audit.cpp` untracked) — run `git status --porcelain` for the exact list; the review-critical ones are `core/libs/prx/sceKernelAliases/sce_kernel_aliases.cpp` (name-based fallback + Eighth-milestone promotions + Ninth-milestone scePaf lookup change), `core/libs/prx/scePafWaveI/sce_paf_wave_i.cpp` (fread→fputc label fix), `core/libs/prx/sceKernelHwDrivers/sce_kernel_hw_drivers.cpp` (LoadCore upgrades), `core/libs/prx/sceKernelWaveC/sce_kernel_wave_c.cpp` (`sm_memmove_fill` handler + registration swap + stub-audit comments), `core/libs/prx/scePspsdkExtended/sce_pspsdk_extended.cpp` (three pending lines removed), `core/libs/prx/sceVshTraceCatalog/sce_vsh_trace_catalog.cpp`, `tools/nid_alias_audit.cpp` (new), `CMakeLists.txt`, `tests/unit/test_runtime_and_gpu.cpp`, `docs/dev/OVERNIGHT_STATUS.md`, the Seventh-milestone audit comments (`sceSysreg/sce_sysreg.cpp`, `sceSysclib/sce_sysclib.cpp`, `sceWaveH/sce_wave_h.cpp`), plus the First–Third milestone files (`sceCrypto/sce_deflt.cpp`, `sceVshHw/sce_vsh_hw.cpp`, `tests/unit/test_sce_deflt.cpp`, regenerated `docs/dev/PROGRESS.md` / `progress-map.svg`). Nothing committed or pushed; the diff is left for review.
- SFMT's guest context layout and several error codes remain assumptions requiring hardware verification. RTC local timezone behavior uses the host timezone. Open questions resolved by the Ninth milestone (documented, not hidden): the KDebugForKernel `0xD636B827` DipswAll-vs-RemoveByDebugSection ambiguity (4-byte SHA-1 prefix collision; DB lists both names; registry binds the real DipswAll handler), the scePaf fread/fputc mislabel (PSPSDK name typo; fixed), the `scePowerUnregitserCallback` typo NID `0xDB9D28DD` (DB lists both spellings as separate firmware NIDs), the `scePowerCheckWlanCoexistenceClock` NID pair `0x693F6CF0`/`0xA85880D0` (both trace-observed in `registry.tsv`), and the `0xEF2EE8C1` `sceKernelGetUserSystemLibWork` casing (trace-observed spelling variant of uofw's `sceKernelGetUsersystemLibWork`). Still open: the `sceImpose` `0x8C943191` Get-prefix label ambiguity (DB+SHA-1 vs registry.tsv+PSPSDK disagree; registry binding stands) and the label-level ambiguity in collision groups `0x35B7662E`/`0x3951AF53`/`0x7C8A5503`/`0xB7251823` (all safe stubs; no behavioral risk).

## Next tasks

1. The ROADMAP `*_ok`-style stub-target upgrade task is **complete** (Seventh milestone): every remaining bounded sub-group of the 92-alias scan is evidence-blocked, with dated audit comments at the six registration sites. Future promotions need uofw bodies, hardware probing, or register/struct-format documentation (ROADMAP line 61: do not invent behavior). The PSPSDK export audit (Eighth milestone) shows 0/3,156 imports missing; the residual 79 pending are the 5 honest `sceMpeg` media-gap stubs and 74 unresolved hex placeholders. The runtime alias audit (`tools/nid_alias_audit.cpp`) re-verifies integrity after any registration change and supersedes ROADMAP item "extend `tools/vsh_trace_report.py` to flag `*_ok` targets".
2. The name↔NID cross-reference audit (Ninth milestone) is **complete**: 0 unexplained NID↔name mismatches remain. All 55 Check-C SHA-1 mismatches are firmware-trace-observed NIDs verified in `registry.tsv`; the 5 SHA-1 prefix-collision groups are resolved against trace/DB evidence with no rewiring. The only residue is label-level ambiguity in the collision groups and the `sceImpose` `0x8C943191` Get-prefix question — all safe stubs, all documented above; resolving them needs hardware NID verification, not more static analysis.
3. Open-ended research (not evidence-blocked, but low expected yield): resolving the 74 placeholder NIDs via PSPLibDoc public metadata would yield names but not behavior; auditing success-only handlers (`mm_load`/`kd_ok` family) against PSPSDK/public docs where behavior is genuinely documented. Any new NID must still be verified against uofw export files before implementing.
4. Continue `music_browser` research with the existing capture tools. Its historical catalog lacks verified behavior. Record missing evidence if captures are unavailable.
5. Revisit media gaps such as MPEG demultiplexing and ATRAC only when a reliable implementation path is available.

Keep firmware, keys, commercial assets, raw captures and disassembly out of commits. Preserve user changes. The overnight prompt leaves commits and pushes for review.

## Tenth milestone (2026-12-28): post-merge audit re-run and baseline lock; gap wiring deferred to handoff

**Context.** The community-fork merge (`3be3815`, Milestones 1–9) was merged as
`1e02893`, rebuilt, re-tested, and pushed to `origin/main`; CI passed on Ubuntu and
Windows. This milestone re-ran the stub-detection audit against the merged registry,
locked the post-merge baseline in unit tests, and — per direction — deferred the 28
identified cross-library wiring gaps to a handoff report (`HARD_TASKS_HANDOFF.md`,
kept outside the repository) instead of forcing them in-tree.

**Audit re-run** (`kd_audit_crossref.py`, with stub detection fixed to classify a
handler as a stub by address multiplicity — threshold 100 — instead of hardcoded
addresses):

- 2,186 trivial-handler registrations across five files (`sce_core_extras.cpp` 92,
  `sce_kernel_drivers.cpp` 300, `sce_kernel_wave_c.cpp` 293, `sce_wave_g.cpp` 237,
  `sce_wave_h.cpp` 1,264); 30,177 dump entries; 983 distinct handler addresses;
  three shared stub addresses (20,470 / 5,272 / 102 entries — the linker ICF folds
  identical stub bodies).
- Verdicts over the audited names: **28 REAL_ELSEWHERE_GAP** (17 kernel-side +
  11 user-side), **350 COVERED**, **1,804 STUB_ONLY**, **4 NO_FIRMWARE_NID** (the
  `sceMpeg` subtitle/`YCrCbToRgba` quartet stays a documented stub — no firmware
  NID evidence exists for it).
- Every one of the 28 gaps has a real handler registered elsewhere in the merged
  registry. The complete verified wiring map (source pair → target pair, including
  the registration-order constraints that force the Me*/sysmem wires into the trace
  catalog) is recorded in the handoff report; nothing in this commit invents a NID,
  signature, or return value.

**Line-344 finding.** `sce_kernel_aliases.cpp:344` wires `sceDisplay_driver`
`0x0043973F` via `lookup_user_handler(reg, "sceDisplay", "sceDisplayGetBrightness")`,
which resolves through the SHA-1 NID to the `ce_ok` safe stub at
`(sceDisplay, 0x31C4BAA8)` (`sce_core_extras.cpp:94`) — a stub-to-stub alias. The
real handler lives at `(sceDisplay_driver, 0x1A1A282F)` (`sce_display.cpp:376`,
`implemented=1` in the dump). The fix belongs to the deferred wiring pass.

**Baseline-lock test.** `tests/unit/test_runtime_and_gpu.cpp` gains a table-driven
block asserting 25 firmware-observed `(library, NID)` pairs re-verified against
`anypsp-nid-dump.exe` output (all `implemented=1`, exact names: display
`0x1A1A282F/0x3A5621E0/0x43BA0974`, `Kernel_Library` memcpy/memset, SysMem
`0x8AE776AF`, UtilsForKernel PTRIG pair, four `sceFont` NIDs, the Me* family
`0xB37562AA/0x0DEFA6A5/0xC4EDA9F4/0x92D3BAA1`, SysMem `0x13F4A0DE/0xFAF29F34/
0x476F687A`, Ge `0xE47E40E4` in both `sceGe_driver` and `sceGe_user`) plus 7
cross-library handler-sharing groups. These are the real bindings adjacent to the
28 gaps; locking them guards the merge result while the gaps themselves stay open.

**Commands / results.**

- Pre-change baseline: `build/Release/anypsp_unit_tests.exe` → 2,523 checks, 0
  failures (post-merge state).
- `cmake --build build --config Release --parallel 4` succeeded.
- `build/Release/anypsp_unit_tests.exe` → **2,637 checks, 0 failures** (+114:
  25 locked pairs × 4 assertions + 7 sharing groups × 2 assertions).
- `ctest --test-dir build -C Release --output-on-failure` → **7/7 passed**
  (130.9 s).
- `build/Release/anypsp-nid-dump.exe` → 30,177 entries (unchanged; this milestone
  touches no registration).
- `py tools/progress.py --write docs/dev/PROGRESS.md --write-svg
  docs/dev/progress-map.svg` → no diff; coverage counts unchanged, so the generated
  files were not committed.

**Changed files.** `tests/unit/test_runtime_and_gpu.cpp` (baseline-lock block),
`docs/dev/OVERNIGHT_STATUS.md` (this section + handoff pointer).

**Limitations.** The 28 gaps remain open by decision, not by inability: each needs
the guarded `wire_pair`-style registration pass described in the handoff report,
with registration-order care (sources registered in `sce_vsh_hw.cpp` must be wired
from the trace catalog, which runs after it; the Me*/sysmem sources are exactly
that case). The 1,804 STUB_ONLY names have no real handler anywhere and stay out of
scope. No PSP behavior changed in this milestone — the test block only locks
existing, dump-verified bindings.

**Next tasks.**

1. Execute the deferred wiring pass exactly as specified in `HARD_TASKS_HANDOFF.md`
   (28 target pairs; re-run the audit afterwards and confirm every REAL_ELSEWHERE_GAP
   closes with no regression in stub multiplicity or COVERED counts).
2. Keep the 4 NO_FIRMWARE_NID `sceMpeg` stubs documented until firmware NID evidence
   arrives; do not invent NIDs.
3. The STUB_ONLY backlog (1,804 names) and the `music_browser` (0/203) / MPEG /
   ATRAC research items from the Ninth-milestone list remain unchanged.

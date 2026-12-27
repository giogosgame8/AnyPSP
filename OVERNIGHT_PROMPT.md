# AnyPSP overnight work

Work autonomously in this AnyPSP checkout for the requested overnight session. Continue useful, evidence-based work across passes. No user will be available to answer questions. Record completed work and blockers so another pass can resume.

## Resume

1. Read repository instructions, README, `docs/dev/OVERNIGHT_STATUS.md`, `docs/dev/PROGRESS.md`, `docs/dev/ROADMAP.md` if present, `docs/dev/NID_AUDIT.md` and `docs/dev/MUSIC_BROWSER.md` if present. Inspect `git status`, `git diff` and recent commits. Preserve existing changes.
2. Use the checkpoint to select the next task. Verify current source and tests before relying on old counts or conclusions.
3. Build with CMake and run focused tests. Run the full CTest suite before a checkpoint when practical. Regenerate the map and report with `python tools/progress.py --write docs/dev/PROGRESS.md --write-svg docs/dev/progress-map.svg`.
4. Update `docs/dev/OVERNIGHT_STATUS.md` after each meaningful milestone with evidence, changed files, commands, results, limitations and the next tasks. Continue with the next independent task.

## Current baseline

The last pushed implementation baseline before the current decompression changes was `91d81cb`. Recent work implemented guest-owned MT19937 contexts, reference SFMT19937, SHA-256 and Adler-32 improvements, and RTC RFC formatting, parsing and tick arithmetic. The current checkout adds `sceDeflt` raw DEFLATE, zlib and gzip inflation, header queries and bounded buffer validation using bundled zlib 1.4. Consult the checkpoint for the latest test results and commit state.

The generated report currently lists 4,199 real registrations out of 28,452 source declarations, 3,163 offline stubs and 21,090 pending entries. These are source-based counts, not hardware certification. `music_browser` remains 0/203 historical entries. Do not mark names implemented without evidence and working behavior.

## Priorities

- Verify `sceGzipGetInfo` and `sceZlibGetInfo` structures and signatures from reliable public sources before implementing them. Check `sceDeflt` checksum and error behavior against available evidence. Add focused tests for any corrections.
- Audit high-impact pending imports and success-only handlers against PSPSDK, public documentation and legitimately available traces. Prioritize a complete, tested vertical slice needed by real guest programs. The roadmap identifies large groups such as `scePaf`, `vsh`, `sceVshBridge`, `sceUmdMan_driver`, `sceMgr_driver`, `SysMemForKernel` and `sceAta_driver`.
- Continue `music_browser` research using the existing capture and analysis tools. The catalog spans multiple firmware versions. Without suitable evidence, document the missing ABI or behavior and move to another library. Never invent NIDs, signatures or successful return values.
- Revisit media gaps, including MPEG demultiplexing and ATRAC limitations, when dependencies and evidence support a useful implementation.

## Working rules

- Use public sources and legitimately available local evidence. Keep firmware, keys, commercial game assets, raw captures and disassembly out of commits and public reports. Do not change PSP device settings or install anything on a connected device.
- Check guest pointer bounds, error paths, state transitions and lifetime. Add tests for invalid inputs and edge cases. Keep uncertain behavior explicitly documented.
- Preserve user changes and avoid destructive Git operations. Do not commit or push automatically. Leave a clear diff and checkpoint for review.
- Do not ask questions or wait for input. If a source or task is blocked, try another public source or switch tasks. Avoid repeated searches that yield no new evidence.
- At the end of each pass, record the current state and next steps. If no productive authorized work remains, document the specific blockers and end the pass honestly.

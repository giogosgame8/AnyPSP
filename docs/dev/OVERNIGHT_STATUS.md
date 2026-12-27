# Overnight checkpoint

## State at handoff

The last pushed baseline before the current commit was `91d81cb`. This checkpoint accompanies the current `sceDeflt` and setup update. Inspect `git log -1`, `git status` and `git diff` for the exact checkout state before continuing.

The current work implements raw DEFLATE, zlib and gzip inflation with bounded guest buffers using bundled zlib 1.4. It adds header validation and gzip name/comment and compressed-data queries. The two GetInfo exports are pending because their PSP structures have not been verified. Tests include independent compressed vectors, checksums, malformed streams and short output buffers.

Recent commits also improved MT19937 guest contexts, SFMT19937 reference sequences, SHA-256 and Adler-32 handling, and RTC formatting, parsing and tick arithmetic.

## Coverage

The generated source report currently shows 4,199 real registrations out of 28,452 declarations, 3,163 offline stubs and 21,090 pending entries. `sceDeflt` shows 10/12 real registrations and `music_browser` remains 0/203. These counts come from source scanning and do not certify PSP hardware behavior. The two corrected pending registrations lower the previous real count by two.

## Verification

- Release build with `cmake --build build --config Release --parallel 4` succeeded.
- `build/Release/anypsp_unit_tests.exe` passed 1,938 checks.
- `ctest --test-dir build -C Release --output-on-failure` passed all 7 tests, including integration and the progress and music-browser checks.
- The launcher parsed without PowerShell syntax errors and `opencode.json` parsed as JSON. OpenCode and model inference were not launched.
- SFMT's guest context layout and several error codes remain assumptions requiring hardware verification. RTC local timezone behavior uses the host timezone.

## Next tasks

1. Find reliable public signatures and structures for `sceGzipGetInfo` and `sceZlibGetInfo`. Check decompression checksum and error conventions against evidence before changing them.
2. Audit pending and success-only handlers against PSPSDK, public documentation and available traces. Select one useful, testable group and implement it end to end.
3. Continue `music_browser` research with the existing capture tools. Its historical catalog lacks verified behavior. Record missing evidence if captures are unavailable.
4. Revisit media gaps such as MPEG demultiplexing and ATRAC only when a reliable implementation path is available.

Keep firmware, keys, commercial assets, raw captures and disassembly out of commits. Preserve user changes. The overnight prompt leaves commits and pushes for review.

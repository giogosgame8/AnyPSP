# Music browser interface capture

This kernel-mode PSPSDK plugin watches for `music_browser_module` and the
related music common, player and parser modules. It records their imported
and exported function NIDs and text-relative offsets for exports in the text
segment. It does not record audio, call arguments or return values.
It polls every 250 ms, so very short-lived modules can be missed.

An optional mode also copies the loaded browser's executable text to the
memory stick for local disassembly. It is off unless
`ms0:/seplugins/music_browser_capture_dump_text.txt` exists. The capture can
contain copyrighted firmware code. Keep it local and do not commit it.

## Build

With PSPDEV installed, run `make` in this directory. The result is
`music_capture.prx`. The source has been cross-compiled with PSPDEV, but still
needs testing on real hardware.

## Capture on a PSP

1. Back up `ms0:/seplugins/VSH.TXT` and copy `music_capture.prx` to
   `ms0:/seplugins/`.
2. Add `ms0:/seplugins/music_capture.prx 1` as a new line in `VSH.TXT`.
   Keep the existing entries. This is a kernel plugin, so keep a way to
   disable it from recovery if VSH fails to start.
3. Restart VSH, open Music, and leave the browser open for a few seconds.
   Open a track, return to the browser, then exit Music.
4. Copy `ms0:/seplugins/music_browser_capture.log` to your computer. The
   plugin appends to this file on subsequent sessions. Remove its VSH entry
   or change `1` to `0` when finished.
5. Run `python tools/music_browser_report.py music_browser_capture.log --json`
   from the AnyPSP repository. The report lists observed NIDs and offsets.

## Optional executable-text capture

Create the empty opt-in file named above before restarting VSH. Open Music
and leave the browser open for a few seconds. Look for a `[TEXT_DUMP]` line
in the log and the matching `music_browser_text_*.bin` on the memory stick.
Remove the opt-in file when finished. Existing captures are never overwritten.
If a capture is skipped, check whether a file with the same firmware version
and text size already exists.

Copy the capture and log to your computer. Run
`python tools/music_browser_text_analyze.py CAPTURE.bin music_browser_capture.log`
for export offsets and conservative static call graphs. To produce an
Allegrex disassembly, add `--listing browser-disassembly.txt` with
`psp-objdump` on PATH. The tool checks the module UID, address and size
against the log. It cannot determine function behavior from NIDs alone.
Review all files before sharing and never commit firmware text or disassembly.

The log contains module and library metadata, including module addresses.
Review it before sharing. A NID or offset alone does not establish a function's
behavior. `[CAPTURE_TRUNCATED]` means some table entries could not be collected.

## Historical NID candidates

`python tools/music_browser_nid_lookup.py 03816C9F --firmware 6.60` looks up
the PSPLibDoc candidate correspondence. The source's inferred pairs are not
verified ABI matches. Only explicitly recorded firmware versions are accepted.
The checked-in data comes from the PSPLibDoc revision recorded in
`tools/data/music_browser_nid_families.json`. To regenerate it, pass the
`obfuscations.csv` and `obfuscation_pairs.csv` files from that revision to
`tools/import_music_browser_nids.py` with `--source-revision` and optionally
`--catalog-output` to produce the pending C++ registration lines.

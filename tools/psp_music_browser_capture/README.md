# Music browser interface capture

This kernel-mode PSPSDK plugin watches for `music_browser_module` and the
related music common, player and parser modules. It records their imported
and exported function NIDs and text-relative offsets for exports in the text
segment. It does not record audio, code bytes, call arguments or return values.
It polls every 250 ms, so very short-lived modules can be missed.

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

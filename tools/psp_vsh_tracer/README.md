# AnyPSP VSH & Media Tracer (`vsh_tracer.prx`)

A small, clean-room PSPSDK **read-only** kernel plugin for recording what modules and NIDs load on **your own physical PSP** while you browse the VSH/XMB, Music player, and visualizer.

## What It Records
Writes plain text to `ms0:/seplugins/vsh_trace.log`:
- **`[MOD_LOAD]`**: module name, UID, version, attribute, text base/size, and entry address whenever a new module loads (`vshmain`, `paf`, `content_browser`, `music_browser`, `music_player`, `music_parser`, etc.).
- **`[IMPORT_LIB]` / `[NID]`**: every library and imported NID hash referenced by that module.
- **`[EXPORT_LIB]` / `[EXP_NID]`**: every library and exported NID hash exposed by that module.
- **`[SNAP]`**: periodic display mode, pixel format, framebuffer address, button presses, CPU/bus clocks, and battery state every 500 ms (or on button change).

> **Clean-room note:** This plugin does **not** dump Sony firmware, PRX binaries, or copyrighted assets. Keep your local `vsh_trace.log` out of public commits — share only interface/NID observations.

## Build (PSPSDK)
```sh
cd tools/psp_vsh_tracer
make
```
Produces `vsh_tracer.prx`.

## Install on PSP (ARK-4 / PRO / ME)
1. Copy `vsh_tracer.prx` to `ms0:/seplugins/vsh_tracer.prx`.
2. Add this line to `ms0:/seplugins/vsh.txt`:
   ```text
   ms0:/seplugins/vsh_tracer.prx 1
   ```
3. Reboot VSH, browse the XMB, open **Music**, play a track, and cycle through the **visualizer** modes.
4. Connect the PSP via USB and grab `ms0:/seplugins/vsh_trace.log`.

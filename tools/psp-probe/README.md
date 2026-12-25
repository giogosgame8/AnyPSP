# AnyPSP Probe Plugin (`anypsp_probe.prx`)

A lightweight, **clean-room, metadata-only** PSP PRX plugin for logging runtime state while navigating XMB (VSH) or running homebrew/games on a real CFW PSP.

## What It Logs
Every 5 seconds it writes `ms0:/seplugins/anypsp_probe.json` containing:
- Timestamp tick (`sceRtcGetCurrentTick`)
- Display mode, resolution, buffer width, and pixel format
- CPU & bus clock frequency (MHz)
- Loaded module **metadata only**: name, attributes, `text_size`, `data_size`, `bss_size`

> **Clean-room guarantee:** Does **not** dump firmware, BIOS, cryptographic keys, raw code bytes, or copyrighted assets.

## Building (requires `pspdev` / `pspsdk`)

```bash
cd tools/psp-probe
make
```

This produces `anypsp_probe.prx`.

## Installing on Your PSP

1. Copy `anypsp_probe.prx` to `ms0:/seplugins/anypsp_probe.prx`.
2. Add the following line to enable it in **XMB (VSH)** (`ms0:/seplugins/vsh.txt`) and/or **GAME** (`ms0:/seplugins/game.txt`):
   ```text
   ms0:/seplugins/anypsp_probe.prx 1
   ```
3. Reboot your PSP (or restart VSH).
4. After using XMB/homebrew, grab `ms0:/seplugins/anypsp_probe.json` and share it to prioritize missing PRX modules and display/clock targets.

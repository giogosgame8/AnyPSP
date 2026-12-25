# AnyPSP Probe Plugin (`anypsp_probe.prx`)

A lightweight, **clean-room, user-mode, metadata-only** PSP PRX plugin for logging runtime state and in-game behavior while navigating XMB (VSH) or running homebrew/games on a real CFW PSP.

## Safety Design
- **User-mode only (`PSP_MODULE_USER`)** — never modifies flash, kernel drivers, or syscalls.
- **Read-only queries** — uses `sceCtrlPeekBufferPositive` without altering the game's sampling mode/cycle.
- **Low CPU & I/O impact** — polls every 100 ms at low priority (`0x38`) and batches events in an 8 KB RAM buffer before flushing to Memory Stick.
- **Bounded disk usage** — the event log stops appending automatically at **512 KB**.

## What It Logs
1. **`ms0:/seplugins/anypsp_probe.json`** (latest snapshot, updated every 5 seconds):
   - Timestamp tick (`sceRtcGetCurrentTick`)
   - Display mode, resolution, buffer width, and pixel format
   - CPU/bus clock frequency (MHz), battery percent, and charging state
   - Free memory & max contiguous block size
   - Current button state + event log status
   - Loaded module **metadata only**: name, attributes, `text_size`, `data_size`, `bss_size`
2. **`ms0:/seplugins/anypsp_probe_events.jsonl`** (append-only event timeline, capped at 512 KB):
   - `session_start` / `session_stop`
   - `buttons` (press/release transitions with timestamps)
   - `display_change` (resolution/buffer/format changes)
   - `clock_change` (CPU/bus frequency shifts)
   - `battery_change` (percentage/charging changes)
   - `memory_change` (free/max block shifts ≥ 64 KB)
   - `module_loaded` / `module_unloaded` (checked every 1 second)
   - `power_event` (suspend/resume/AC callbacks)

> **User-mode note:** On some firmwares, hardware/system buttons (`HOME`, `VOL+`, `VOL−`, `SCREEN`, `NOTE`, `HOLD`) are intercepted by the OS and may not appear in user-mode button bits, though their *effects* (clock/display/module/power/memory changes) are still recorded.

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
4. Use XMB/games normally (try pausing, HOME menu, etc.), then share `ms0:/seplugins/anypsp_probe.json` and `ms0:/seplugins/anypsp_probe_events.jsonl` to prioritize missing PRX modules and runtime behavior targets.

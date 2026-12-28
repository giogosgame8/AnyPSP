# AnyPSP Usage Guide

## Inspecting an ELF / PRX

```bash
anypsp-recomp input.elf --inspect
```

Prints ELF header details, program segments, `sceModuleInfo` metadata (if present), and all imported/exported library names and NIDs.

## Recompiling to Native C++20

```bash
anypsp-recomp input.elf --out ./recomp_out --emit-report
```

Generates:
- `recomp_funcs.hpp` — declarations for every discovered `func_XXXXXXXX(anypsp::CpuContext*)`
- `recomp_funcs.cpp` — lifted C++20 implementations
- `main.cpp` — runtime bootstrap harness that loads ELF segments into `GuestMemory`, registers dispatch entries & NID handlers, and invokes the entry point
- `CMakeLists.txt` — build file linking against `anypsp_runtime` and `anypsp_prx`
- `recomp_report.json` (when `--emit-report` is passed) — summary of discovered functions, imports, and unimplemented/fallback instructions

Use the decrypted `.prx` (the `DATA.PSP` inside an `EBOOT.PBP`) or a decrypted `.elf`.

Build and run the generated project:

```bash
cmake -S recomp_out -B recomp_out/build -DANYPSP_SOURCE_DIR=<path to AnyPSP> -DANYPSP_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build recomp_out/build --config Release
./recomp_out/build/recompiled_app
```

Options of the generated program:

| Option | Effect |
|--------|--------|
| `--root <dir>` | Folder that holds `ms0/` and `disc0/` (default: `anypsp_root`, created if missing) |
| `--disc <file>` | Use an ISO or CSO image of your own disc as `disc0:`. `disc0.iso` or `disc0.cso` in the root folder is used without this option |
| `--window` | Show the screen in a window (Windows only) |
| `--osk-text <text>` | What the on-screen keyboard returns when there is no window to type in |
| `--confirm-deletes` | Without a window, also confirm questions about deleting saves (otherwise they are cancelled) |
| `--dump-frame <file.ppm>` | Save one frame as an image |
| `--max-vblanks <n>` | Exit after `n` screen refreshes |

Keys in the window:

| Key | PSP button |
|-----|------------|
| Arrow keys | Directional pad |
| `Z` / `X` / `A` / `S` | Cross / Circle / Square / Triangle |
| `Q` / `W` | L / R |
| `Enter` / `Space` | Start / Select |

Messages, save lists and the on-screen keyboard appear over the picture. Type the keyboard's text on the
computer's keyboard and confirm with `Enter`, or cancel with `Escape`. Without a window a dialog confirms
itself after about two seconds, except when it asks to delete something.

Saves are in `ms0/PSP/SAVEDATA` in the root folder. They are not encrypted, so they cannot be
exchanged with a real PSP or with other emulators.

## Saving a Picture
Set `ANYPSP_SAVE_FRAME=<vblank>:<file>` to write the picture shown at that vblank (60 per second) as a BMP file and end the
program. It works without a window, for example to compare what a program draws before and after a change:

```bash
ANYPSP_SAVE_FRAME=120:frame.bmp ./my_program
```

## Running Diagnostics

```bash
python tools/diagnostics.py summary docs/run-report-fixtures/stop-missing-nid.json
python tools/diagnostics.py summary docs/run-report-fixtures/stop-missing-nid.json --json
```

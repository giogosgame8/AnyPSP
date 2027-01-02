# AnyPSP

[![CI](https://github.com/giogosgame8/AnyPSP/actions/workflows/ci.yml/badge.svg)](https://github.com/giogosgame8/AnyPSP/actions/workflows/ci.yml)
[![License: GPL v2](https://img.shields.io/badge/License-GPL_v2-blue.svg)](https://www.gnu.org/licenses/old-licenses/gpl-2.0.en.html)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](https://isocpp.org/)

**AnyPSP** is an open-source, clean-room toolkit inspired by [`boykopovar/AnyPS5`](https://github.com/boykopovar/AnyPS5) that converts decrypted **PlayStation Portable (PSP)** executables (`EBOOT.ELF` / `.prx`) into **native Windows and Linux executables** — without running a standalone emulator process at runtime.

> **Disclaimer:** AnyPSP is an independent project created for interoperability, research, software preservation, and compatibility. It is **not** affiliated with, endorsed by, or sponsored by Sony Interactive Entertainment. AnyPSP does **not** include, distribute, or require copyrighted Sony firmware, BIOS dumps, cryptographic keys, proprietary libraries, or commercial game ROMs/ISOs/EBOOTs.

---

## What works today

*Measured on 2027-01-01. Games get their fixes through the PSP functions they use, never through code for a single game.*

- **Games:** of 20 commercial games that were tried, 18 get into the game itself. A whole race of Ridge Racer 2 runs at 60 pictures a
  second. The others were mostly seen for their first minutes, and none has been played from start to end: [list of games](docs/user/GAMES.md).
- **Compared with a real PSP:** 645 of the 746 [pspautotests](https://github.com/hrydgard/pspautotests) in the measured groups give
  the output that was recorded on one ([results by group](docs/dev/ROADMAP.md#tasks-plan-of-2026-12-28)).
- **On Windows:** a launcher that builds and starts games, drawing on the graphics card at up to 8 times the sharpness, sound, videos,
  saves, the on-screen keyboard and gamepads.
- **Optional:** smoother edges, better enlarging, clearer textures, shaded corners, shadows, glow and texture packs. Without a choice, games
  look as on a PSP, only sharper.
- **Multiplayer:** ad hoc play between programs on one computer and, if you allow it, between the computers of a home network, checked with
  recordings of two PSPs (not yet with two real computers). In Ridge Racer 2 two
  players can race each other ([how to](docs/user/USAGE.md#multiplayer)).
- **Missing:** multiplayer over the internet, and a window, sound and gamepads on Linux. [What comes next](docs/dev/ROADMAP.md).

- **The PSP's own menu**: with the system files of your own PSP, its menu runs, starts games and manages one memory stick that all
  games share ([how to](docs/user/USAGE.md#the-psps-own-menu)).

Much of AnyPSP's code was written with the help of an AI.

## Help wanted

- **Try games you own** and [report what you see](https://github.com/giogosgame8/AnyPSP/issues/new?template=1_game_report.yml), good or bad. No programming needed: the [playtesting guide](docs/user/TESTING.md) shows how.
- **Test other computers**: graphics cards from AMD and Intel, real gamepads, Linux.
- **Compare with a real PSP**: pictures, sounds and timing.
- **Write C++**: [CONTRIBUTING.md](CONTRIBUTING.md#where-to-start) has tasks to start with, the [roadmap](docs/dev/ROADMAP.md) all the others.

Never post games, Sony files or keys.

---

## Coverage of the PSP's functions

The map counts every function known from the PSP's firmware. Most of them are parts of its menu and drivers that games never call.
Of the functions that [PPSSPP](https://github.com/hrydgard/ppsspp) has a working version of, AnyPSP lacked 541 when they were
compared on 2026-12-28 ([details](docs/dev/ROADMAP.md#milestone-f---replace-the-stubs-most-needed-first)).

![AnyPSP Status Map](docs/dev/progress-map.svg)

See [docs/dev/PROGRESS.md](docs/dev/PROGRESS.md) for the full breakdown. Regenerate anytime with `python tools/progress.py --write docs/dev/PROGRESS.md --write-svg docs/dev/progress-map.svg`.

`Real` counts registered NIDs whose handler body is non-constant (stateful or functional); handlers that only return a constant or halt the context are counted as stubs, so wiring a no-op handler no longer inflates the real total.

---

## Architecture

Unlike the PS5 (x86-64, which can be relinked), the PSP uses a 32-bit **MIPS Allegrex CPU + FPU + VFPU**, a fixed-function **GE (Graphics Engine)** display-list GPU, and a **Media Engine** coprocessor. AnyPSP combines a **static recompiler** with a **native PRX/NID runtime**:

```mermaid
flowchart LR
    ELF["Decrypted PSP ELF / PRX"] --> LOADER["core/loader<br/>ELF32, sceModuleInfo, NIDs"]
    LOADER --> MIPS["core/mips<br/>Allegrex + FPU + VFPU Decoder"]
    MIPS --> RECOMP["core/recompiler<br/>CFG + C++20 Emitter<br/>(anypsp-recomp)"]
    RECOMP --> GEN["Generated C++20 Project<br/>func_XXXXXXXX(CpuContext*)"]
    GEN --> BUILD["Native Compiler<br/>MSVC / GCC / Clang"]
    RUNTIME["core/runtime<br/>CpuContext, GuestMemory,<br/>Dispatch, Interpreter, Fibers"] --> BUILD
    PRX["core/libs/prx<br/>sceKernel, sceIo, sceDisplay,<br/>sceGe, sceCtrl, sceAudio, sceMedia"] --> BUILD
    GPU["core/gpu<br/>GE Display-List Parser & Backend"] --> BUILD
    BUILD --> BIN["Native Windows / Linux Executable"]
    BIN --> DIAG["tools/diagnostics.py<br/>JSON Run & Crash Reports"]
```

---

## Just play (Windows)

Get the ZIP file from the [releases](https://github.com/giogosgame8/AnyPSP/releases), unpack it and start `anypsp-launcher.exe`. Nothing
has to be installed, and Visual Studio is not needed. You need your own games. This is a beta; see the [list of games](docs/user/GAMES.md)
and the [usage guide](docs/user/USAGE.md#the-launcher-windows).

---

## Quickstart for developers

### Prerequisites
- **CMake 3.22+**
- **C++20 compiler** (MSVC 2022, GCC 11+, or Clang 14+)
- **Python 3.10+** (for diagnostics and end-to-end integration tests)

### Build & Test

```bash
# Configure
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DANYPSP_BUILD_TESTS=ON

# Build
cmake --build build --config Release --parallel

# Run all unit & integration tests
ctest --test-dir build -C Release --output-on-failure
```

On Windows with Visual Studio 2022 preset:

```powershell
cmake --preset msvc-x64
cmake --build --preset msvc-x64
ctest --preset msvc-x64
```

### Play (Windows)

`build/Release/anypsp-launcher.exe` shows the games in your folders, builds them and starts them. See the [usage guide](docs/user/USAGE.md#the-launcher-windows).

### Recompile a Decrypted ELF

```bash
# Inspect ELF headers, sceModuleInfo, imports/exports, and NIDs
./build/anypsp-recomp path/to/input.elf --inspect

# Generate a standalone C++20 project
./build/anypsp-recomp path/to/input.elf --out ./recomp_out --emit-report
```

### Diagnostics & Progress Tools

Inspect structured JSON run/crash reports (missing NIDs, unknown opcodes, indirect-jump misses):

```bash
python tools/diagnostics.py summary docs/run-report-fixtures/stop-missing-nid.json --json
```

Generate the **AnyPS5-style NID & opcode coverage report** (declared/found vs. working/implemented):

```bash
python tools/progress.py --markdown
python tools/progress.py --json
```

---

## Documentation

- [Usage Guide](docs/user/USAGE.md)
- [Games](docs/user/GAMES.md)
- [Architecture Overview](docs/dev/ARCHITECTURE.md)
- [Build Guide](docs/dev/BUILD.md)
- [Coding Conventions](docs/dev/CONVENTIONS.md)
- [Diagnostics Workflow](docs/dev/DIAGNOSTICS.md)
- [Progress & Coverage](docs/dev/PROGRESS.md)
- [Roadmap](docs/dev/ROADMAP.md)
- [Contributing](CONTRIBUTING.md)
- [Code of Conduct](CODE_OF_CONDUCT.md)

---

## License

Licensed under the **GNU General Public License v2.0** — see [LICENSE](LICENSE).

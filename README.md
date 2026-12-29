# AnyPSP

[![CI](https://github.com/giogosgame8/AnyPSP/actions/workflows/ci.yml/badge.svg)](https://github.com/giogosgame8/AnyPSP/actions/workflows/ci.yml)
[![License: GPL v2](https://img.shields.io/badge/License-GPL_v2-blue.svg)](https://www.gnu.org/licenses/old-licenses/gpl-2.0.en.html)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](https://isocpp.org/)

**AnyPSP** is an open-source, clean-room toolkit inspired by [`boykopovar/AnyPS5`](https://github.com/boykopovar/AnyPS5) that converts decrypted **PlayStation Portable (PSP)** executables (`EBOOT.ELF` / `.prx`) into **native Windows and Linux executables** — without running a standalone emulator process at runtime.

> **Disclaimer:** AnyPSP is an independent project created for interoperability, research, software preservation, and compatibility. It is **not** affiliated with, endorsed by, or sponsored by Sony Interactive Entertainment. AnyPSP does **not** include, distribute, or require copyrighted Sony firmware, BIOS dumps, cryptographic keys, proprietary libraries, or commercial game ROMs/ISOs/EBOOTs.

---

## Status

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

## Quickstart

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
- [Architecture Overview](docs/dev/ARCHITECTURE.md)
- [Build Guide](docs/dev/BUILD.md)
- [Coding Conventions](docs/dev/CONVENTIONS.md)
- [Diagnostics Workflow](docs/dev/DIAGNOSTICS.md)
- [Progress & Coverage](docs/dev/PROGRESS.md)
- [Roadmap](docs/dev/ROADMAP.md)
- [Contributing](CONTRIBUTING.md)
- [Code of Conduct](CODE_OF_CONDUCT.md)

---

## Project Status

AnyPSP is in early **v0.1.0** foundation bring-up. Core ELF/PRX loading, NID hashing/registry, Allegrex integer decoding, C++20 static recompilation, guest memory, fallback interpreter, core HLE PRX stubs, GE display-list parsing, end-to-end synthetic ELF recompilation, and diagnostics reporting are working and tested in CI.

See [ROADMAP.md](docs/dev/ROADMAP.md) for upcoming milestones (full VFPU execution, cooperative threading, real homebrew bring-up).

## License

Licensed under the **GNU General Public License v2.0** — see [LICENSE](LICENSE).

# Contributing to AnyPSP

Thank you for your interest in contributing to AnyPSP!

## Clean-Room & Legal Rules
1. Never submit copyrighted Sony firmware, BIOS images, encryption keys, SDK headers, or commercial game binaries (ROMs, ISOs, EBOOTs, PRXs).
2. Automated tests must only use synthetic fixtures or self-assembled MIPS machine code.
3. Base PRX/NID behavior descriptions on clean-room documentation and observed public homebrew interfaces.

## Where to start

**Without programming:** play your own games and report what you see, see the [playtesting guide](docs/user/TESTING.md).

**With C++**, roughly from small to large. Open an issue before you begin, so that nobody does the same work twice:

- The text of the homebrew DDLC-LOVE is a little too wide for its box (fonts: `core/libs/prx/sceFont`).
- Tilting a gamepad as one more way to steer, in `core/libs/prx/sceCtrl`.
- The recordings of real PSPs that still differ, listed in `tests/fixtures/pspautotests_results.json`. Each is a small program with
  the output that a PSP gave; `tools/run_pspautotests.py` runs them.
- PSP functions that are stubs, in `core/libs/prx/`. [PROGRESS.md](docs/dev/PROGRESS.md) counts them. Only with a public source for what
  they do: never invent a NID or a behavior.
- Sound, window and gamepads on Linux, best with one SDL backend. Sound plugs in at `host_audio.hpp`.
- Drawing with Vulkan, for Linux and the Steam Deck. Today a graphics card draws with Direct3D 11 only.

The [roadmap](docs/dev/ROADMAP.md) has the rest. Fixes are made for all games, never for a single one.

**With the help of an AI** is fine, as much of AnyPSP was made that way. Say so in the pull request, and check the result against a
recording, a test or a public source.

## Development Workflow
1. Fork the repository and create a feature branch.
2. Build and verify all tests pass:
   ```bash
   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
   cmake --build build --parallel
   ctest --test-dir build --output-on-failure
   ```
3. Format C++ changes using `.clang-format` (C++20, 4-space indent, 100-col limit).
4. Open a pull request describing your change and test coverage.

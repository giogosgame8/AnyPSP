# Contributing to AnyPSP

Thank you for your interest in contributing to AnyPSP!

## Clean-Room & Legal Rules
1. Never submit copyrighted Sony firmware, BIOS images, encryption keys, SDK headers, or commercial game binaries (ROMs, ISOs, EBOOTs, PRXs).
2. Automated tests must only use synthetic fixtures or self-assembled MIPS machine code.
3. Base PRX/NID behavior descriptions on clean-room documentation and observed public homebrew interfaces.

## How to Contribute
- **NID Implementations:** Pick an unimplemented NID from `core/libs/prx/` or open a `NID implementation request` issue.
- **CPU / VFPU Opcodes:** Expand `core/mips/decoder.cpp`, `core/recompiler/emitter.cpp`, and `core/runtime/interpreter.cpp` with matching unit tests.
- **GE Graphics Backend:** Help build OpenGL/Vulkan backends on top of `anypsp::gpu::GeBackend`.
- **Homebrew Bring-up:** Test open-source/homebrew decrypted ELFs and share diagnostics JSON summaries.

## Recommended Discussions Categories
When enabling GitHub Discussions on a fork or mirror, we recommend:
- **Game bring-up** — tracking homebrew and compatibility progress
- **NID implementations** — coordinating PRX module coverage
- **Q&A** — build, recompilation, and tooling questions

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

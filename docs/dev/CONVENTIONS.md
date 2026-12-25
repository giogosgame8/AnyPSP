# Coding Conventions

- **Standard:** C++20 (`CMAKE_CXX_STANDARD 20`, no compiler extensions).
- **Formatting:** See `.clang-format` (LLVM base, 4-space indent, 100-column limit).
- **Naming:**
  - Namespaces: `anypsp`, `anypsp::loader`, `anypsp::mips`, `anypsp::recompiler`, `anypsp::gpu`, `anypsp::nid`, `anypsp::prx`
  - Types / Classes / Structs: `PascalCase`
  - Functions / Methods: `snake_case`
  - Generated guest functions: `func_XXXXXXXX(anypsp::CpuContext* ctx)`
- **Error Handling:** Fail loudly with descriptive exceptions and/or structured JSON diagnostic reports via `DiagnosticsReporter`.
- **Clean-Room Rule:** Never embed proprietary keys, BIOS code, or commercial binary dumps.

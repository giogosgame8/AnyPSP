# Build Guide

## Linux (GCC / Clang)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DANYPSP_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

## Windows (MSVC 2022)

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DANYPSP_BUILD_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

## Ninja Preset

```bash
cmake --preset ninja-release
cmake --build --preset ninja-release
```

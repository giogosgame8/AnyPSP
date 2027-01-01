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

## Comparing with a real PSP

```bash
python tools/run_pspautotests.py cpu/ gpu/ --build build --repeat 2 --baseline tests/fixtures/pspautotests_results.json
```

downloads pspautotests, runs the chosen groups and names every test that passed before and does not any more. After an
improvement, write the results of all groups with `--json` and update the stored file.

## Measuring speed

`python tests/bench/cpu_bench.py` writes small programs to recompile; each prints a checksum that must not change. The target
`anypsp_ge_bench` measures drawing, with `ANYPSP_GPU=1` on the graphics card, and `compare 60` checks the card against the CPU. With the environment variable `ANYPSP_SKIP_WAITS=1` a recompiled program does not sleep, so
its run time is the time it computes. Add `--max-vblanks <n>` to end it after a fixed number of pictures.

## The download for Windows

It is built with [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) and has parts of that compiler in it, so that players need nothing
else. `.github/workflows/release.yml` has all steps: it builds and tests AnyPSP, packs it with `tools/pack_release.py`, and builds and runs
programs with the packed files. Pushing a tag such as `v0.1.0-beta.1` publishes the result; one with a hyphen becomes a beta. The text of
the release is `docs/user/RELEASE.md`.

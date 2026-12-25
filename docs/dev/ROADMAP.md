# Roadmap

## v0.1.0 — Foundation (Current)
- [x] ELF32/PRX loader, relocations, `sceModuleInfo`, `.lib.ent`/`.lib.stub` parser
- [x] SHA-1 NID helper and registry
- [x] Allegrex integer + FPU/VFPU metadata decoder
- [x] Static recompiler (`anypsp-recomp`) emitting readable C++20 with delay-slot accuracy
- [x] `CpuContext`, `GuestMemory`, `DispatchTable`, fallback interpreter, `DiagnosticsReporter`
- [x] Core HLE PRX modules (`sceKernel`, `sceIo`, `sceDisplay`, `sceGe`, `sceCtrl`, `sceAudio`, `sceMedia`)
- [x] GE display-list parser & pluggable `GeBackend` interface
- [x] End-to-end synthetic ELF recompilation & native execution test
- [x] `tools/diagnostics.py` JSON summary CLI

## v0.2.0 — Bring-up & VFPU
- [ ] Full VFPU arithmetic, matrix, and prefix execution in emitter + interpreter
- [ ] Jump-table recovery improvements for switch statements
- [ ] Cooperative fiber/thread switching across Windows Fibers & POSIX `ucontext`
- [ ] Expanded `sceKernel` / `sceIo` / `sceRtc` / `sceUtils` NID coverage

## v0.3.0 — Graphics & Media
- [ ] OpenGL / Vulkan `GeBackend` implementation
- [ ] Texture swizzling & CLUT decoding
- [ ] Optional SDL2 input & audio backends
- [ ] `sceMpeg` / `sceAtrac3plus` / `sceAudiocodec` high-level media decoding

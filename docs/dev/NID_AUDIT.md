# Auditing public SDK imports

Build the optional registry dumper, then compare its runtime entries with a local
checkout of [PSPSDK](https://github.com/pspdev/pspsdk).

```sh
cmake -S . -B build -DANYPSP_BUILD_NID_AUDIT=ON
cmake --build build --config Release --target anypsp-nid-dump
python tools/audit_pspsdk_exports.py --sdk-src /path/to/pspsdk/src --registry-exe /path/to/anypsp-nid-dump
```

For multi-configuration builds the executable is usually in `build/Release`.
Use `--json` for individual function results or `--all` for every library.
The audit compares function imports by library and NID. It does not cover
firmware-only exports, variables, or runtime correctness. The `implemented`
flag is a registry classification and requires behavioral tests to validate.
`anypsp-nid-dump` prints 0 for a missing function, 1 for one with a handler of its
own, and 2 for one that only answers "fine" like many others.

The MPEG implementation supports PSMF header queries, context and elementary
stream buffer lifetimes, and ring-buffer producer callbacks. AVC/ATRAC decoding
and consuming/demultiplexing ring-buffer data remain unimplemented.

Virtual audio, SRC and Output2 share a reserved PCM channel. Their output is
resampled to the host rate and queued through the existing audio engine.
Vaudio effect processing, automatic level control and deeper buffering are
not emulated. Nonzero effect and ALC requests return an error. Microphone
input is still unimplemented.

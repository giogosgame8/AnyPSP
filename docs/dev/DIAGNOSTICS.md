# Diagnostics Workflow

AnyPSP emits structured JSON reports when encountering:
- `missing_nid` — a guest call targets an unregistered or unimplemented PRX NID
- `unknown_instruction` — decoder or emitter encounters an unsupported opcode
- `indirect_jump_miss` — `dispatch(ctx, addr)` misses and `--strict` mode is enabled
- `bad_memory_access` — out-of-bounds read/write in `GuestMemory`
- `runtime_exception` — unexpected execution trap

## CLI Usage

```bash
python tools/diagnostics.py summary docs/run-report-fixtures/stop-missing-nid.json
python tools/diagnostics.py summary docs/run-report-fixtures/stop-missing-nid.json --json
```

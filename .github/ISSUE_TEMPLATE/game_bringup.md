---
name: Game / homebrew bring-up
about: Track bring-up progress for a homebrew or legally dumped decrypted ELF/PRX
title: "[Bring-up]: "
labels: bring-up
---

## Title / Homebrew Name
- Name:
- Source (homebrew URL / synthetic fixture):

## Status
- [ ] Parsed by `anypsp-recomp --inspect`
- [ ] Recompiled to C++20 cleanly
- [ ] Compiled natively
- [ ] Reached `module_start` / `main`
- [ ] Renders frames / completes execution

## Missing NIDs or Instructions
Paste output from `python tools/diagnostics.py summary <report.json>`.

## Legal Reminder
Never attach copyrighted ROMs, ISOs, EBOOTs, firmware, or keys.

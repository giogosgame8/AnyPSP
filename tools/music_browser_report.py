#!/usr/bin/env python3
"""Summarize music_browser interfaces from a read-only VSH tracer log.

Each log should describe one firmware/session. An observed import is a dependency,
not evidence that the function was called. Offsets are meaningful only in the
same module build. No function behavior is inferred from a NID.
"""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import re

LIB = re.compile(r'^\[(IMPORT|EXPORT)_LIB\]\s+mod=(\S+)\s+lib=(\S+)')
NID = re.compile(r'^\[(NID|EXP_NID)\]\s+(\S+)::0x([0-9a-fA-F]{8})\b')
OFFSET = re.compile(r'^\[EXP_OFFSET\]\s+mod=(\S+)\s+lib=(\S+)\s+nid=0x([0-9a-fA-F]{8})\s+offset=0x([0-9a-fA-F]{8})\b')
MODULE = re.compile(r'^\[MOD_LOAD\].*?\bname=(\S+)')


def browser_module(name):
    return name.lower().removesuffix('.prx').removesuffix('_module') == 'music_browser'


def analyze(lines):
    imports, exports = defaultdict(set), defaultdict(set)
    offsets = {}
    current = None
    for raw in lines:
        line = raw.strip()
        if MODULE.match(line):
            current = None
        elif m := LIB.match(line):
            current = m.group(1), m.group(2), m.group(3)
        elif m := OFFSET.match(line):
            offsets[m.group(1), m.group(2), int(m.group(3), 16)] = int(m.group(4), 16)
        elif (m := NID.match(line)) and current:
            direction, mod, lib = current
            if m.group(2) != lib:
                continue
            key = lib, int(m.group(3), 16)
            if direction == 'IMPORT' and m.group(1) == 'NID':
                imports[key].add(mod)
            elif direction == 'EXPORT' and m.group(1) == 'EXP_NID':
                exports[key].add(mod)

    keys = sorted(key for key in set(imports) | set(exports)
                  if key[0].lower() == 'music_browser'
                  or any(browser_module(m) for m in imports[key] | exports[key]))
    rows = []
    for lib, nid in keys:
        owners = sorted(exports[lib, nid])
        rows.append({
            'library': lib, 'nid': f'{nid:08X}',
            'importers': sorted(imports[lib, nid]),
            'exporters': owners,
            'text_offsets': {owner: f'{offsets[owner, lib, nid]:08X}' for owner in owners
                             if (owner, lib, nid) in offsets},
        })
    return rows


def markdown(rows):
    lines = ['# music_browser interface observations', '',
             'Imports indicate dependencies, not executed calls. Missing exporters may be absent from the capture.', '',
             '| Library | NID | Exported by | Imported by | Text offsets |',
             '| --- | --- | --- | --- | --- |']
    for row in rows:
        offsets = ', '.join(f'{m}: 0x{o}' for m, o in row['text_offsets'].items())
        lines.append(f"| {row['library']} | `{row['nid']}` | {', '.join(row['exporters']) or 'unobserved'} | "
                     f"{', '.join(row['importers']) or 'unobserved'} | {offsets or 'unavailable'} |")
    return '\n'.join(lines) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace', type=Path, help='Local VSH tracer log')
    parser.add_argument('--json', action='store_true', help='Emit JSON instead of Markdown')
    args = parser.parse_args()
    with args.trace.open(encoding='utf-8', errors='replace') as trace:
        rows = analyze(trace)
    print(json.dumps(rows, indent=2) if args.json else markdown(rows), end='\n' if args.json else '')


if __name__ == '__main__':
    main()

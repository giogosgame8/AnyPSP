#!/usr/bin/env python3
"""Build candidate music_browser NID families from PSPLibDoc CSV metadata.

Usage: python tools/import_music_browser_nids.py obfuscations.csv obfuscation_pairs.csv output.json
The source's inferred pairs are not evidence of equivalent function behavior.
"""

import argparse
from collections import defaultdict
import csv
import json
from pathlib import Path
import re

SOURCE = 'https://github.com/pspdev/psplibdoc'


def build_map(events, pairs):
    versions = defaultdict(set)
    graph = defaultdict(set)
    for row in events:
        if len(row) != 6 or row[:2] != ['music_browser.prx', 'music_browser']:
            continue
        _, _, old, new, kind, nid = row
        if kind not in ('OLD', 'NEW') or not re.fullmatch(r'[0-9A-Fa-f]{8}', nid):
            raise ValueError(f'Invalid event {row}')
        nid = nid.upper()
        versions[old if kind == 'OLD' else new].add(nid)
        graph[nid]
    for row in pairs:
        if len(row) != 2 or not all(s.startswith('music_browser_') for s in row):
            continue
        a, b = (s.removeprefix('music_browser_').upper() for s in row)
        if not all(re.fullmatch(r'[0-9A-F]{8}', n) for n in (a, b)):
            raise ValueError(f'Invalid pair {row}')
        if a not in graph or b not in graph:
            raise ValueError(f'Pair absent from events {row}')
        graph[a].add(b)
        graph[b].add(a)
    families, seen = [], set()
    for nid in sorted(graph):
        if nid in seen:
            continue
        todo, family = [nid], set()
        while todo:
            current = todo.pop()
            if current in family:
                continue
            family.add(current)
            todo.extend(graph[current] - family)
        seen.update(family)
        per_version = {}
        for version, nids in sorted(versions.items()):
            matches = sorted(family & nids)
            if len(matches) > 1:
                raise ValueError(f'Ambiguous family in {version}: {matches}')
            if matches:
                per_version[version] = matches[0]
        families.append({'id': min(family), 'nids': sorted(family), 'versions': per_version})
    return {'source': SOURCE,
            'note': 'Candidate families inferred by PSPLibDoc; behavior and ABI are unverified.',
            'families': families}


def catalog_lines(data):
    nids = sorted({nid for family in data['families'] for nid in family['nids']})
    lines = ['    // Historical music_browser NIDs from PSPLibDoc obfuscation metadata.']
    lines.extend(f'    reg.register_handler("music_browser", 0x{nid}u, "music_browser_{nid}", &libdoc_pending_stub, false);'
                 for nid in nids)
    return '\n'.join(lines) + '\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('events', type=Path)
    parser.add_argument('pairs', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--source-revision', help='PSPLibDoc commit used for the input files')
    parser.add_argument('--catalog-output', type=Path, help='Also write C++ registration lines for the pending catalog')
    args = parser.parse_args()
    with args.events.open(encoding='utf-8', newline='') as events, args.pairs.open(encoding='utf-8', newline='') as pairs:
        data = build_map(csv.reader(events), csv.reader(pairs))
    data['source_revision'] = args.source_revision
    args.output.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')
    if args.catalog_output:
        args.catalog_output.write_text(catalog_lines(data), encoding='utf-8')


if __name__ == '__main__':
    main()

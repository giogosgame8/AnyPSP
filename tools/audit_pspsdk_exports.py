"""Compare PSPSDK function imports with the actual AnyPSP runtime registry.

Build with -DANYPSP_BUILD_NID_AUDIT=ON, then run this script with
--sdk-src /path/to/pspsdk/src --registry-exe /path/to/anypsp-nid-dump.
Only function imports are compared. An implemented flag is a registry claim,
not evidence of correct behavior. Runtime tests are still required.
"""

import argparse
import json
from pathlib import Path
import re
import subprocess
from collections import Counter, defaultdict


IMPORT = re.compile(r'\bIMPORT_FUNC\s*"([^"]+)"\s*,\s*(0x[\da-fA-F]+)\s*,\s*(\w+)')


def load_sdk(root):
    exports = {}
    for path in sorted(root.rglob('*')):
        if not path.is_file() or path.suffix.lower() != '.s':
            continue
        for library, nid, name in IMPORT.findall(path.read_text(encoding='utf-8', errors='replace')):
            exports[library, int(nid, 16)] = name
    return exports


def load_registry(executable):
    result = subprocess.run([str(executable.resolve())], check=True, capture_output=True, encoding='utf-8')
    entries = {}
    for line in result.stdout.splitlines():
        library, nid, name, implemented = line.split('\t')
        entries[library, int(nid, 16)] = (name, implemented == '1')
    return entries


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sdk-src', required=True, type=Path)
    parser.add_argument('--registry-exe', required=True, type=Path)
    parser.add_argument('--json', action='store_true', help='Print per-function results as JSON')
    parser.add_argument('--all', action='store_true', help='Include entries marked implemented in the table')
    args = parser.parse_args()
    if not args.sdk_src.is_dir():
        parser.error('--sdk-src must be an existing directory')
    sdk, registry = load_sdk(args.sdk_src), load_registry(args.registry_exe)
    if not sdk:
        parser.error('No IMPORT_FUNC entries found under --sdk-src')
    counts = defaultdict(Counter)
    entries = []
    for (library, nid), name in sorted(sdk.items()):
        registered = registry.get((library, nid))
        status = 'missing' if registered is None else 'marked_implemented' if registered[1] else 'pending'
        counts[library][status] += 1
        entries.append(dict(library=library, nid=f'{nid:08X}', name=name, status=status,
                            registered_name=registered[0] if registered else None))
    if args.json:
        print(json.dumps({'libraries': counts, 'functions': entries}, indent=2))
    else:
        print('Library\tTotal\tMarked implemented\tPending\tMissing')
        for library, c in sorted(counts.items()):
            if args.all or c['pending'] or c['missing']:
                print(f"{library}\t{sum(c.values())}\t{c['marked_implemented']}\t{c['pending']}\t{c['missing']}")
        total = sum(counts.values(), Counter())
        print(f"Total\t{len(sdk)}\t{total['marked_implemented']}\t{total['pending']}\t{total['missing']}")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())

#!/usr/bin/env python3
"""Look up candidate music_browser NID correspondences across firmware versions."""

import argparse
import json
from pathlib import Path
import re

DATA = Path(__file__).resolve().parent / 'data/music_browser_nid_families.json'


def lookup(data, nid, firmware=None):
    nid = nid.upper().removeprefix('0X')
    if not re.fullmatch(r'[0-9A-F]{8}', nid):
        raise ValueError('NID must be eight hexadecimal digits')
    for family in data['families']:
        if nid in family['nids']:
            if firmware is not None:
                if firmware not in family['versions']:
                    raise ValueError(f'No recorded correspondence for firmware {firmware}')
                return {'family': family['id'], 'input': nid, 'firmware': firmware,
                        'candidate_nid': family['versions'][firmware]}
            return {'family': family['id'], 'input': nid, 'nids': family['nids'],
                    'versions': family['versions']}
    raise ValueError(f'Unknown music_browser NID {nid}')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('nid', help='Eight hexadecimal digits, optionally prefixed with 0x')
    parser.add_argument('--firmware', help='Exact firmware version recorded in the source metadata')
    args = parser.parse_args()
    data = json.loads(DATA.read_text(encoding='utf-8'))
    try:
        result = lookup(data, args.nid, args.firmware)
    except ValueError as exc:
        parser.error(str(exc))
    result['note'] = data['note']
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()

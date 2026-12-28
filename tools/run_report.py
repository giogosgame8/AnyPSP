#!/usr/bin/env python3
"""Tell what a recompiled program needed that AnyPSP only pretends to do.

A recompiled program writes the report when it is started with `--report run.json`.
The output lists the functions it called that are stubs, and whether code was interpreted.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path

from progress import scan_prx_nids

KINDS = {
    "offline": "Only returns a fixed value, or behaves as if the hardware or service were absent",
    "pending": "Missing",
}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("reports", type=Path, nargs="+", help="files written with --report")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()

    status = {(library, int(entry["nid"], 16)): entry["status"]
              for library, module in scan_prx_nids(args.root)["modules"].items() for entry in module["nids"]}
    calls: dict[str, dict[str, int]] = {kind: {} for kind in KINDS}
    functions, interpreted = set(), 0
    for path in args.reports:
        report = json.loads(path.read_text(encoding="utf-8"))
        for function in report["functions"]:
            key = (function["library"], int(function["nid"], 16))
            functions.add(key)
            kind = status.get(key, "implemented")
            if kind in calls:
                name = f"{function['library']}.{function['name']}"
                calls[kind][name] = calls[kind].get(name, 0) + function["calls"]
        interpreted += len(report["interpreted"])

    print(f"{len(functions)} different functions called in {len(args.reports)} runs")
    for kind, title in KINDS.items():
        if calls[kind]:
            print(f"\n{title}:")
            for name, count in sorted(calls[kind].items(), key=lambda item: -item[1]):
                print(f"  {count:9}  {name}")
    if interpreted:
        print(f"\n{interpreted} places in the code were interpreted. Recompile with `--entries <report>` to include them.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

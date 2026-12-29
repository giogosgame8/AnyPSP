#!/usr/bin/env python3
"""Tell what a recompiled program needed that AnyPSP only pretends to do.

A recompiled program writes the report when it is started with `--report run.json`.
The output says why it stopped, which functions it called that are stubs, which graphics
commands were ignored, and whether code was interpreted.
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


GE_COMMANDS = {0x25: "smooth edges", 0x26: "leave out patches that face away"}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("reports", type=Path, nargs="+", help="files written with --report")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    args = parser.parse_args()

    status = {(library, int(entry["nid"], 16)): entry["status"]
              for library, module in scan_prx_nids(args.root)["modules"].items() for entry in module["nids"]}
    calls: dict[str, dict[str, int]] = {kind: {} for kind in KINDS}
    functions, interpreted = set(), 0
    ignored: dict[int, int] = {}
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
        for command in report.get("ignored_ge_commands", []):
            ignored[command["command"]] = ignored.get(command["command"], 0) + command["count"]
        if "error" in report:
            guest = report["guest"]
            print(f"{path} stopped at {guest['pc']} (called from {guest['ra']}): {report['error']['message']}\n")

    print(f"{len(functions)} different functions called in {len(args.reports)} runs")
    for kind, title in KINDS.items():
        if calls[kind]:
            print(f"\n{title}:")
            for name, count in sorted(calls[kind].items(), key=lambda item: -item[1]):
                print(f"  {count:9}  {name}")
    if ignored:
        print("\nGraphics commands that were ignored:")
        for command, count in sorted(ignored.items(), key=lambda item: -item[1]):
            print(f"  {count:9}  0x{command:02X} {GE_COMMANDS.get(command, 'not documented')}")
    if interpreted:
        print(f"\n{interpreted} places in the code were interpreted. Recompile with `--entries <report>` to include them.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

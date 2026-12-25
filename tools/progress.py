#!/usr/bin/env python3
"""AnyPSP progress & coverage tracker (inspired by AnyPS5's progress map).

Scans:
- core/libs/prx/**/*.cpp for reg.register_by_name(lib, name, handler, implemented)
- core/mips/decoder.hpp for enum class Op entries (decoded opcodes)
- core/runtime/interpreter.cpp for handled `case mips::Op::...:` labels

Reports declared/found vs. implemented/working counts and percentages.
"""

from __future__ import annotations

import argparse
import json
import re
from collections import defaultdict
from pathlib import Path
from typing import Any

REGISTER_RE = re.compile(
    r'reg\.register_by_name\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*&?\w+\s*(?:,\s*(true|false))?\s*\)'
)
OP_ENUM_RE = re.compile(r"^\s*([A-Z][A-Za-z0-9_]+)\s*(?:=\s*0)?\s*,", re.MULTILINE)
OP_CASE_RE = re.compile(r"case\s+mips::Op::([A-Z][A-Za-z0-9_]+)\s*:")


def scan_prx_nids(root: Path) -> dict[str, Any]:
    prx_dir = root / "core" / "libs" / "prx"
    modules: dict[str, dict[str, Any]] = defaultdict(
        lambda: {"implemented": 0, "stubbed": 0, "total": 0, "nids": []}
    )
    total_impl = 0
    total_stub = 0

    for cpp in sorted(prx_dir.rglob("*.cpp")):
        text = cpp.read_text(encoding="utf-8")
        for lib, name, impl_flag in REGISTER_RE.findall(text):
            is_impl = impl_flag != "false"
            m = modules[lib]
            m["total"] += 1
            if is_impl:
                m["implemented"] += 1
                total_impl += 1
            else:
                m["stubbed"] += 1
                total_stub += 1
            m["nids"].append({"name": name, "implemented": is_impl})

    total = total_impl + total_stub
    pct = (total_impl / total * 100.0) if total else 0.0
    return {
        "total_declared": total,
        "total_implemented": total_impl,
        "total_stubbed": total_stub,
        "percent_implemented": round(pct, 1),
        "modules": {
            k: {
                "implemented": v["implemented"],
                "stubbed": v["stubbed"],
                "total": v["total"],
                "percent": round((v["implemented"] / v["total"] * 100.0) if v["total"] else 0.0, 1),
                "nids": v["nids"],
            }
            for k, v in sorted(modules.items())
        },
    }


def scan_mips_opcodes(root: Path) -> dict[str, Any]:
    dec_hpp = (root / "core" / "mips" / "decoder.hpp").read_text(encoding="utf-8")
    enum_match = re.search(r"enum\s+class\s+Op\s*:\s*uint16_t\s*\{(.*?)\};", dec_hpp, re.S)
    declared: set[str] = set()
    if enum_match:
        for name in OP_ENUM_RE.findall(enum_match.group(1)):
            if name not in ("Unknown", "VfpuGeneric"):
                declared.add(name)

    interp_cpp = (root / "core" / "runtime" / "interpreter.cpp").read_text(encoding="utf-8")
    implemented = {n for n in OP_CASE_RE.findall(interp_cpp) if n in declared}

    total = len(declared)
    impl = len(implemented)
    pct = (impl / total * 100.0) if total else 0.0
    return {
        "total_decoded": total,
        "total_executed": impl,
        "percent_executed": round(pct, 1),
        "pending": sorted(declared - implemented),
    }


def render_markdown(data: dict[str, Any]) -> str:
    nids = data["nids"]
    ops = data["opcodes"]
    lines = [
        "# AnyPSP Progress & Coverage",
        "",
        "Measured across functions **known & declared** in `core/libs/prx` and opcodes in `core/mips/decoder.hpp`",
        "(matching the coverage methodology of `boykopovar/AnyPS5`).",
        "",
        "## Summary",
        "",
        "| Area | Declared / Found | Working / Implemented | Stubbed / Pending | Coverage |",
        "|------|-----------------|----------------------|-------------------|----------|",
        f"| **PRX NIDs** | {nids['total_declared']} | {nids['total_implemented']} | {nids['total_stubbed']} | **{nids['percent_implemented']:.1f}%** |",
        f"| **MIPS / FPU / VFPU Opcodes** | {ops['total_decoded']} | {ops['total_executed']} | {ops['total_decoded'] - ops['total_executed']} | **{ops['percent_executed']:.1f}%** |",
        "",
        "## PRX Library Breakdown",
        "",
        "| Library | Declared | Implemented | Stubbed | Coverage |",
        "|---------|----------|-------------|---------|----------|",
    ]
    for lib, info in nids["modules"].items():
        lines.append(
            f"| `{lib}` | {info['total']} | {info['implemented']} | {info['stubbed']} | {info['percent']:.1f}% |"
        )
    lines.append("")
    if ops["pending"]:
        lines.append("## Decoded Opcodes Pending Execution")
        lines.append("")
        lines.append(", ".join(f"`{p}`" for p in ops["pending"]))
        lines.append("")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description="Report AnyPSP NID and opcode coverage.")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--json", action="store_true", help="Emit JSON output")
    parser.add_argument("--markdown", action="store_true", help="Emit Markdown report")
    parser.add_argument("--write", type=Path, help="Write Markdown report to file")
    args = parser.parse_args()

    data = {
        "nids": scan_prx_nids(args.root),
        "opcodes": scan_mips_opcodes(args.root),
    }

    if args.write:
        args.write.parent.mkdir(parents=True, exist_ok=True)
        args.write.write_text(render_markdown(data), encoding="utf-8")

    if args.json:
        print(json.dumps(data, indent=2))
    elif args.markdown or not args.write:
        print(render_markdown(data))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

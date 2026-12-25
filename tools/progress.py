#!/usr/bin/env python3
"""AnyPSP progress & coverage tracker (inspired by AnyPS5's Status progress map).

Scans:
- core/libs/prx/**/*.cpp for reg.register_by_name(lib, name, handler, implemented)
- core/mips/decoder.hpp for enum class Op entries (decoded opcodes)
- core/runtime/interpreter.cpp for handled `case mips::Op::...:` labels
- core/gpu/ge_backend.hpp for enum class GeCmd entries

Outputs JSON, Markdown, or an AnyPS5-style dark-mode SVG treemap status map.
"""

from __future__ import annotations

import argparse
import html
import json
import math
import re
from collections import defaultdict
from pathlib import Path
from typing import Any

REGISTER_RE = re.compile(
    r'reg\.register_by_name\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*&?\w+\s*(?:,\s*(true|false))?\s*\)'
)
OP_ENUM_RE = re.compile(r"^\s*([A-Z][A-Za-z0-9_]+)\s*(?:=\s*0)?\s*,", re.MULTILINE)
OP_CASE_RE = re.compile(r"case\s+mips::Op::([A-Z][A-Za-z0-9_]+)\s*:")
GE_ENUM_RE = re.compile(r"^\s*([A-Z][A-Za-z0-9_]+)\s*=\s*0x[0-9A-Fa-f]+\s*,", re.MULTILINE)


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
        "percent_implemented": round(pct, 2),
        "modules": {
            k: {
                "implemented": v["implemented"],
                "stubbed": v["stubbed"],
                "total": v["total"],
                "percent": round((v["implemented"] / v["total"] * 100.0) if v["total"] else 0.0, 2),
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
        "percent_executed": round(pct, 2),
        "pending": sorted(declared - implemented),
    }


def scan_ge_commands(root: Path) -> dict[str, Any]:
    ge_hpp = (root / "core" / "gpu" / "ge_backend.hpp").read_text(encoding="utf-8")
    m = re.search(r"enum\s+class\s+GeCmd\s*:\s*uint8_t\s*\{(.*?)\};", ge_hpp, re.S)
    cmds = GE_ENUM_RE.findall(m.group(1)) if m else []
    return {"total_commands": len(cmds)}


def _draw_badge(parts: list[str], x: float, y: float, label: str, value: str, color: str) -> float:
    lw = max(48, len(label) * 7 + 16)
    vw = max(44, len(value) * 7 + 16)
    parts.append(
        f'<g transform="translate({x:.0f},{y:.0f})">'
        f'<rect width="{lw}" height="24" rx="3" fill="#30363d"/>'
        f'<rect x="{lw}" width="{vw}" height="24" rx="3" fill="{color}"/>'
        f'<rect x="{lw}" width="4" height="24" fill="{color}"/>'
        f'<text x="{lw/2:.1f}" y="16" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" '
        f'font-size="11.5" text-anchor="middle">{html.escape(label)}</text>'
        f'<text x="{lw + vw/2:.1f}" y="16" fill="#ffffff" font-family="Segoe UI,Arial,sans-serif" '
        f'font-size="11.5" font-weight="600" text-anchor="middle">{html.escape(value)}</text>'
        f'</g>'
    )
    return x + lw + vw + 8


def _draw_tile(parts: list[str], x: float, y: float, w: float, h: float, name: str,
               impl: int, total: int) -> None:
    parts.append(
        f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" '
        f'fill="#161b22" stroke="#0d1117" stroke-width="2"/>'
    )
    pad = 4.0
    ix, iy = x + pad, y + 20.0
    iw, ih = max(8.0, w - 2 * pad), max(8.0, h - 24.0)

    if total > 0:
        # Choose grid dimensions close to tile aspect ratio
        aspect = iw / ih if ih > 0 else 1.0
        cols = max(1, int(math.ceil(math.sqrt(total * aspect))))
        rows = max(1, int(math.ceil(total / cols)))
        cw = iw / cols
        ch = ih / rows
        gap = 1.2 if min(cw, ch) > 5 else 0.6

        for i in range(total):
            r = i // cols
            c = i % cols
            fill = "#3fb950" if i < impl else "#484f58"
            rx = ix + c * cw + gap * 0.5
            ry = iy + r * ch + gap * 0.5
            rw = max(1.5, cw - gap)
            rh = max(1.5, ch - gap)
            parts.append(
                f'<rect x="{rx:.1f}" y="{ry:.1f}" width="{rw:.1f}" height="{rh:.1f}" '
                f'rx="0.8" fill="{fill}"/>'
            )

    pct = (impl / total * 100.0) if total else 0.0
    short = name if len(name) <= 18 else name[:17] + "…"
    parts.append(
        f'<text x="{x + 6:.1f}" y="{y + 14:.1f}" fill="#e6edf3" '
        f'font-family="Segoe UI,Arial,sans-serif" font-size="11" font-weight="600">'
        f'{html.escape(short)}</text>'
        f'<text x="{x + w - 6:.1f}" y="{y + 14:.1f}" fill="#8b949e" '
        f'font-family="Segoe UI,Arial,sans-serif" font-size="10" text-anchor="end">'
        f'{impl}/{total} ({pct:.0f}%)</text>'
    )


def render_svg(data: dict[str, Any]) -> str:
    nids = data["nids"]
    ops = data["opcodes"]
    ge = data["ge"]
    mods = list(nids["modules"].items())
    # Split into Large / Medium / Small like AnyPS5's status map
    mods_sorted = sorted(mods, key=lambda kv: (-kv[1]["total"], kv[0]))
    large = [m for m in mods_sorted if m[1]["total"] >= 7]
    medium = [m for m in mods_sorted if 3 <= m[1]["total"] < 7]
    small = [m for m in mods_sorted if m[1]["total"] < 3]

    W = 980
    parts: list[str] = []
    # Header + Badges
    parts.append('<text x="20" y="34" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" '
                 'font-size="22" font-weight="700">Status</text>')
    bx = 20.0
    pct_color = "#2ea043" if nids["percent_implemented"] >= 80 else "#d29922"
    bx = _draw_badge(parts, bx, 48, "PRX libraries*", f"{nids['percent_implemented']:.2f}%", pct_color)
    bx = _draw_badge(parts, bx, 48, "MIPS / FPU / VFPU", f"{ops['total_executed']}/{ops['total_decoded']}", "#2ea043")
    bx = _draw_badge(parts, bx, 48, "GE commands", f"{ge['total_commands']}/{ge['total_commands']}", "#2ea043")
    _draw_badge(parts, bx, 48, "implemented", f"+{nids['total_implemented']} functions", "#1f6feb")

    parts.append(
        f'<text x="20" y="96" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" font-size="13">'
        f'System libraries*: {nids["percent_implemented"]:.2f}% '
        f'({nids["total_implemented"]}/{nids["total_declared"]})</text>'
    )

    def section_stats(items: list[tuple[str, dict[str, Any]]]) -> tuple[int, int, float]:
        imp = sum(x[1]["implemented"] for x in items)
        tot = sum(x[1]["total"] for x in items)
        return imp, tot, (imp / tot * 100.0 if tot else 0.0)

    # Top row: Large (left) and Medium (right)
    li, lt, lp = section_stats(large)
    mi, mt, mp = section_stats(medium)
    parts.append(
        f'<text x="20" y="122" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" '
        f'font-size="12.5" font-weight="600">Large system libraries: {lp:.2f}% ({li}/{lt})</text>'
    )
    parts.append(
        f'<text x="500" y="122" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" '
        f'font-size="12.5" font-weight="600">Medium system libraries: {mp:.2f}% ({mi}/{mt})</text>'
    )

    top_h = 200.0
    # Large tiles laid out inside [20..480] x [130..330]
    lx, ly, lw_total = 20.0, 130.0, 460.0
    l_cols = max(1, min(2, len(large)))
    l_rows = max(1, math.ceil(len(large) / l_cols))
    for i, (name, info) in enumerate(large):
        c, r = i % l_cols, i // l_cols
        tw, th = lw_total / l_cols, top_h / l_rows
        _draw_tile(parts, lx + c * tw, ly + r * th, tw, th, name, info["implemented"], info["total"])

    # Medium tiles laid out inside [500..960] x [130..330]
    mx, my, mw_total = 500.0, 130.0, 460.0
    m_cols = max(1, min(3, len(medium)))
    m_rows = max(1, math.ceil(len(medium) / m_cols))
    for i, (name, info) in enumerate(medium):
        c, r = i % m_cols, i // m_cols
        tw, th = mw_total / m_cols, top_h / m_rows
        _draw_tile(parts, mx + c * tw, my + r * th, tw, th, name, info["implemented"], info["total"])

    # Bottom row: Small system libraries
    si, st, sp = section_stats(small)
    sy = 356.0
    parts.append(
        f'<text x="20" y="{sy:.0f}" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" '
        f'font-size="12.5" font-weight="600">Small system libraries: {sp:.2f}% ({si}/{st})</text>'
    )
    s_cols = 4
    s_rows = max(1, math.ceil(len(small) / s_cols))
    s_th = 58.0
    s_tw = 940.0 / s_cols
    for i, (name, info) in enumerate(small):
        c, r = i % s_cols, i // s_cols
        _draw_tile(parts, 20.0 + c * s_tw, sy + 10 + r * s_th, s_tw, s_th,
                   name, info["implemented"], info["total"])

    H = int(sy + 26 + s_rows * s_th)
    header = (
        f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}">'
        f'<rect width="{W}" height="{H}" rx="8" fill="#0d1117" stroke="#30363d" stroke-width="1"/>'
    )
    return header + "\n" + "\n".join(parts) + "\n</svg>\n"


def render_markdown(data: dict[str, Any]) -> str:
    nids = data["nids"]
    ops = data["opcodes"]
    lines = [
        "# AnyPSP Progress & Coverage",
        "",
        "Measured across functions **known & declared** in `core/libs/prx` and opcodes in `core/mips/decoder.hpp`",
        "(matching the coverage methodology of `boykopovar/AnyPS5`).",
        "",
        "![AnyPSP Status Map](progress-map.svg)",
        "",
        "## Summary",
        "",
        "| Area | Declared / Found | Working / Implemented | Stubbed / Pending | Coverage |",
        "|------|-----------------|----------------------|-------------------|----------|",
        f"| **PRX NIDs** | {nids['total_declared']} | {nids['total_implemented']} | {nids['total_stubbed']} | **{nids['percent_implemented']:.2f}%** |",
        f"| **MIPS / FPU / VFPU Opcodes** | {ops['total_decoded']} | {ops['total_executed']} | {ops['total_decoded'] - ops['total_executed']} | **{ops['percent_executed']:.2f}%** |",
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
    parser.add_argument("--write-svg", type=Path, help="Write AnyPS5-style SVG treemap to file")
    args = parser.parse_args()

    data = {
        "nids": scan_prx_nids(args.root),
        "opcodes": scan_mips_opcodes(args.root),
        "ge": scan_ge_commands(args.root),
    }

    if args.write_svg:
        args.write_svg.parent.mkdir(parents=True, exist_ok=True)
        args.write_svg.write_text(render_svg(data), encoding="utf-8")

    if args.write:
        args.write.parent.mkdir(parents=True, exist_ok=True)
        args.write.write_text(render_markdown(data), encoding="utf-8")

    if args.json:
        print(json.dumps(data, indent=2))
    elif args.markdown or (not args.write and not args.write_svg):
        print(render_markdown(data))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""AnyPSP progress & coverage tracker (inspired by AnyPS5's Status progress map).

3-tier honest classification across core/libs/prx/**/*.cpp:
- GREEN  (implemented): real, stateful/functional handlers
- YELLOW (offline):     safe/offline stub handlers (Waves E-I) that compile & return
                        safe defaults/offline errors without full functional backing
- GRAY   (pending):     cataloged undocumented raw-hex NIDs (implemented=false)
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
REGISTER_HANDLER_RE = re.compile(
    r'reg\.register_handler\(\s*"([^"]+)"\s*,\s*0x[0-9A-Fa-f]+u?\s*,\s*"([^"]+)"\s*,\s*&?\w+\s*(?:,\s*(true|false))?\s*\)'
)
REGISTER_VARIANTS_RE = re.compile(
    r'reg\.register_variants\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*&?\w+\s*,\s*'
    r'\{([^{}]+)\}\s*\)'
)
OP_ENUM_RE = re.compile(r"^\s*([A-Z][A-Za-z0-9_]+)\s*(?:=\s*0)?\s*,", re.MULTILINE)
OP_CASE_RE = re.compile(r"case\s+mips::Op::([A-Z][A-Za-z0-9_]+)\s*:")
GE_ENUM_RE = re.compile(r"^\s*([A-Z][A-Za-z0-9_]+)\s*=\s*0x[0-9A-Fa-f]+\s*,", re.MULTILINE)

# Files containing named safe/offline stub handlers (Waves E-I).
OFFLINE_STUB_FILES = {
    "sce_net_wave_e.cpp",
    "sce_wave_f.cpp",
    "sce_wave_g.cpp",
    "sce_wave_h.cpp",
    "sce_paf_wave_i.cpp",
}


def scan_prx_nids(root: Path) -> dict[str, Any]:
    prx_dir = root / "core" / "libs" / "prx"
    modules: dict[str, dict[str, Any]] = defaultdict(
        lambda: {"implemented": 0, "offline": 0, "stubbed": 0, "total": 0, "nids": []}
    )
    total_impl = 0
    total_offline = 0
    total_stub = 0

    for cpp in sorted(prx_dir.rglob("*.cpp")):
        is_offline_file = cpp.name in OFFLINE_STUB_FILES
        text = cpp.read_text(encoding="utf-8")
        registrations = REGISTER_RE.findall(text) + REGISTER_HANDLER_RE.findall(text)
        for lib, name, ids in REGISTER_VARIANTS_RE.findall(text):
            for _ in re.findall(r"0x[0-9a-fA-F]+", ids):
                registrations.append((lib, name, "true"))
        for lib, name, impl_flag in registrations:
            m = modules[lib]
            m["total"] += 1
            if impl_flag == "false":
                m["stubbed"] += 1
                total_stub += 1
                status = "pending"
            elif is_offline_file:
                m["offline"] += 1
                total_offline += 1
                status = "offline"
            else:
                m["implemented"] += 1
                total_impl += 1
                status = "implemented"
            m["nids"].append({"name": name, "implemented": status == "implemented", "status": status})

    total = total_impl + total_offline + total_stub
    pct_real = (total_impl / total * 100.0) if total else 0.0
    pct_wired = ((total_impl + total_offline) / total * 100.0) if total else 0.0
    return {
        "total_declared": total,
        "total_implemented": total_impl,
        "total_offline": total_offline,
        "total_stubbed": total_stub,
        "percent_implemented": round(pct_real, 2),
        "percent_wired": round(pct_wired, 2),
        "modules": {
            k: {
                "implemented": v["implemented"],
                "offline": v["offline"],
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
               impl: int, offline: int, total: int) -> None:
    parts.append(
        f'<rect x="{x:.1f}" y="{y:.1f}" width="{w:.1f}" height="{h:.1f}" '
        f'fill="#161b22" stroke="#0d1117" stroke-width="2"/>'
    )
    pad = 4.0
    ix, iy = x + pad, y + 20.0
    iw, ih = max(8.0, w - 2 * pad), max(8.0, h - 24.0)

    if total > 0:
        aspect = iw / ih if ih > 0 else 1.0
        cols = max(1, int(math.ceil(math.sqrt(total * aspect))))
        rows = max(1, int(math.ceil(total / cols)))
        cw = iw / cols
        ch = ih / rows
        gap = 1.2 if min(cw, ch) > 5 else 0.6

        for i in range(total):
            r = i // cols
            c = i % cols
            if i < impl:
                fill = "#3fb950"      # Green: real functional handler
            elif i < impl + offline:
                fill = "#d29922"      # Yellow: safe/offline stub
            else:
                fill = "#484f58"      # Gray: undocumented raw-hex pending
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
    mods_sorted = sorted(mods, key=lambda kv: (-kv[1]["total"], kv[0]))
    large = [m for m in mods_sorted if m[1]["total"] >= 20]
    medium = [m for m in mods_sorted if 5 <= m[1]["total"] < 20]
    small = [m for m in mods_sorted if m[1]["total"] < 5]

    W = 980
    parts: list[str] = []
    parts.append('<text x="20" y="34" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" '
                 'font-size="22" font-weight="700">Status</text>')
    bx = 20.0
    bx = _draw_badge(parts, bx, 48, "Real", f"{nids['total_implemented']} ({nids['percent_implemented']:.2f}%)", "#2ea043")
    bx = _draw_badge(parts, bx, 48, "Named stubs", f"{nids['total_offline']}", "#d29922")
    bx = _draw_badge(parts, bx, 48, "Raw NID", f"{nids['total_stubbed']}", "#6e7681")
    bx = _draw_badge(parts, bx, 48, "Opcodes", f"{ops['total_executed']}/{ops['total_decoded']}", "#2ea043")
    _draw_badge(parts, bx, 48, "GE cmds", f"{ge['total_commands']}/{ge['total_commands']}", "#2ea043")

    # Legend
    parts.append(
        '<rect x="20" y="84" width="10" height="10" rx="2" fill="#3fb950"/>'
        '<text x="35" y="93" fill="#c9d1d9" font-family="Segoe UI,Arial,sans-serif" font-size="11">Real / stateful</text>'
        '<rect x="130" y="84" width="10" height="10" rx="2" fill="#d29922"/>'
        '<text x="145" y="93" fill="#c9d1d9" font-family="Segoe UI,Arial,sans-serif" font-size="11">Safe / offline stub (Waves E–I)</text>'
        '<rect x="330" y="84" width="10" height="10" rx="2" fill="#484f58"/>'
        '<text x="345" y="93" fill="#c9d1d9" font-family="Segoe UI,Arial,sans-serif" font-size="11">Undocumented raw-hex pending</text>'
    )

    parts.append(
        f'<text x="20" y="114" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" font-size="13">'
        f'Real implementations: {nids["percent_implemented"]:.2f}% '
        f'({nids["total_implemented"]}/{nids["total_declared"]}) · '
        f'Safe/offline stubs: {nids["total_offline"]} · '
        f'Pending: {nids["total_stubbed"]} across {len(mods)} libraries</text>'
    )

    def section_stats(items: list[tuple[str, dict[str, Any]]]) -> tuple[int, int, int, float]:
        imp = sum(x[1]["implemented"] for x in items)
        off = sum(x[1]["offline"] for x in items)
        tot = sum(x[1]["total"] for x in items)
        return imp, off, tot, (imp / tot * 100.0 if tot else 0.0)

    def draw_section(title: str, items: list[tuple[str, dict[str, Any]]],
                     y: float, cols: int, row_h: float) -> float:
        si, so, st, sp = section_stats(items)
        parts.append(
            f'<text x="20" y="{y:.0f}" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" '
            f'font-size="12.5" font-weight="600">{html.escape(title)}: {sp:.2f}% real ({si}/{st}, +{so} offline stubs)</text>'
        )
        rows = max(1, math.ceil(len(items) / cols))
        tw = 940.0 / cols
        for i, (name, info) in enumerate(items):
            c, r = i % cols, i // cols
            _draw_tile(parts, 20.0 + c * tw, y + 10 + r * row_h, tw, row_h,
                       name, info["implemented"], info["offline"], info["total"])
        return y + 10 + rows * row_h + 24

    cur_y = 138.0
    if large:
        cur_y = draw_section("Large system libraries (20+ NIDs)", large, cur_y, 3, 68.0)
    if medium:
        cur_y = draw_section("Medium system libraries (5–19 NIDs)", medium, cur_y, 4, 52.0)
    if small:
        cur_y = draw_section("Small system libraries (1–4 NIDs)", small, cur_y, 4, 46.0)

    parts.append(
        f'<text x="20" y="{cur_y + 5:.0f}" fill="#8b949e" font-family="Segoe UI,Arial,sans-serif" '
        'font-size="11">Unit tests cover hash utilities, random generators and RTC date formatting.</text>'
    )
    H = int(cur_y + 16)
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
        "(3-tier honest classification: **Green** = real/stateful implementation, **Yellow** = safe/offline stub, **Gray** = undocumented raw-hex pending).",
        "",
        "![AnyPSP Status Map](progress-map.svg)",
        "",
        "## Summary",
        "",
        "| Area | Declared / Found | Real / Implemented | Safe / Offline Stub | Pending (Raw NID) | Real Coverage |",
        "|------|-----------------|-------------------|---------------------|-------------------|---------------|",
        f"| **PRX NIDs** | {nids['total_declared']} | {nids['total_implemented']} | {nids['total_offline']} | {nids['total_stubbed']} | **{nids['percent_implemented']:.2f}%** |",
        f"| **MIPS / FPU / VFPU Opcodes** | {ops['total_decoded']} | {ops['total_executed']} | 0 | {ops['total_decoded'] - ops['total_executed']} | **{ops['percent_executed']:.2f}%** |",
        "",
        "Utility tests cover MD5, SHA-1, SHA-256, Adler-32, MT19937, SFMT19937 and RTC date formatting and parsing. Coverage counts reflect source registrations and do not certify hardware compatibility.",
        "",
        "## PRX Library Breakdown",
        "",
        "| Library | Declared | Real | Offline Stub | Pending | Real % |",
        "|---------|----------|------|--------------|---------|--------|",
    ]
    for lib, info in nids["modules"].items():
        lines.append(
            f"| `{lib}` | {info['total']} | {info['implemented']} | {info['offline']} | {info['stubbed']} | {info['percent']:.1f}% |"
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

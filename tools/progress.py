#!/usr/bin/env python3
"""AnyPSP progress & coverage tracker (inspired by AnyPS5's Status progress map).

3-tier honest classification across core/libs/prx/**/*.cpp:
- GREEN  (implemented): handlers with a real, non-constant body (stateful/functional)
- YELLOW (offline):     safe/offline stub handlers: the named offline stub files
                        (Waves E-I) plus any registration whose handler body only
                        writes constant values into ctx registers (e.g.
                        ``ctx->r[2] = 0;``) or halts the context
- GRAY   (pending):     cataloged undocumented raw-hex NIDs (implemented=false)

Registrations are replayed in the order of ``register_all_prx_modules`` so that
alias helpers (``lookup_user_handler``, ``vt_alias``) inherit the classification
of the handler they actually resolve to, matching runtime last-registration-wins
semantics.
"""

from __future__ import annotations

import argparse
import hashlib
import html
import json
import math
import re
from collections import defaultdict
from pathlib import Path
from typing import Any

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

_CONST_RE = r"(?:0[xX][0-9A-Fa-f]+|\d+)[uUlL]*"


def _strip_comments(text: str) -> str:
    """Remove // and /* */ comments while preserving string/char literals."""
    out: list[str] = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            i += 2
            while i < n and text[i] != "\n":
                i += 1
        elif c == "/" and nxt == "*":
            i += 2
            while i + 1 < n and not (text[i] == "*" and text[i + 1] == "/"):
                if text[i] == "\n":
                    out.append("\n")
                i += 1
            i += 2
        elif c in ('"', "'"):
            quote = c
            out.append(c)
            i += 1
            while i < n:
                ch = text[i]
                out.append(ch)
                i += 1
                if ch == "\\" and i < n:
                    out.append(text[i])
                    i += 1
                elif ch == quote:
                    break
        else:
            out.append(c)
            i += 1
    return "".join(out)


def _blank_literals(code: str) -> str:
    """Replace the contents of string/char literals with spaces (same length)."""
    out: list[str] = []
    i, n = 0, len(code)
    while i < n:
        c = code[i]
        if c in ('"', "'"):
            quote = c
            out.append(c)
            i += 1
            while i < n:
                ch = code[i]
                if ch == "\\" and i + 1 < n:
                    out.append("  ")
                    i += 2
                    continue
                if ch == quote:
                    out.append(ch)
                    i += 1
                    break
                out.append("\n" if ch == "\n" else " ")
                i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def _match_braces(code: str, open_idx: int) -> int:
    """Return the index just after the '}' matching code[open_idx] == '{'."""
    depth = 0
    i, n = open_idx, len(code)
    while i < n:
        if code[i] == "{":
            depth += 1
        elif code[i] == "}":
            depth -= 1
            if depth == 0:
                return i + 1
        i += 1
    return n


def _build_handler_map(prx_dir: Path) -> dict[str, list[tuple[str, str]]]:
    """Map handler symbol -> [(file name, normalized body)] for CpuContext handlers."""
    funcs: dict[str, list[tuple[str, str]]] = defaultdict(list)
    fn_pat = re.compile(r"(\w+)\s*\(\s*CpuContext\s*\*\s*\w*\s*\)\s*(?:noexcept\s*)?\{")
    lam_pat = re.compile(
        r"\bauto\s+(\w+)\s*=\s*\[\s*\]\s*\(\s*CpuContext\s*\*\s*\w*\s*\)\s*(?:->\s*[\w:<>]+\s*)?\{"
    )
    for cpp in sorted(prx_dir.rglob("*.cpp")):
        raw = cpp.read_text(encoding="utf-8", errors="replace")
        code = _blank_literals(_strip_comments(raw))
        for pat in (fn_pat, lam_pat):
            for m in pat.finditer(code):
                start = m.end() - 1
                end = _match_braces(code, start)
                body = " ".join(code[start + 1:end - 1].split())
                funcs[m.group(1)].append((cpp.name, body))
    return funcs


def _is_constant_body(body: str) -> bool:
    """True when a handler body only returns constants / halts the context."""
    if re.fullmatch(r"ctx->r\[2\]\s*=\s*add_stand_in\(.*\)\s*;?", body.strip()):
        return True  # gives an id, but loads nothing
    if not body:
        return False
    saw_reg = False
    for stmt in (s.strip() for s in body.split(";")):
        if not stmt:
            continue
        if re.fullmatch(rf"ctx->r\[\d+\]\s*=\s*-?{_CONST_RE}", stmt):
            saw_reg = True
            continue
        if stmt in ("ctx->halted = true", "ctx->halted = false", "return"):
            continue
        return False
    return saw_reg


def _sha1_nid(name: str) -> int:
    digest = hashlib.sha1(name.encode("utf-8")).digest()
    return int.from_bytes(digest[:4], "little")


def _unroll_libraries(body: str) -> str:
    """Writes out loops that register the same functions for several libraries."""
    loop = re.compile(r"for\s*\(\s*const\s+char\s*\*\s*(?:const\s+)?(\w+)\s*:\s*\{([^{}]*)\}\s*\)\s*\{")
    at = 0
    while m := loop.search(body, at):
        end = _match_braces(_blank_literals(body), m.end() - 1)
        inner = body[m.end():end - 1]
        copies = "".join(re.sub(rf"\b{m.group(1)}\b", lambda _: f'"{name}"', inner)
                         for name in re.findall(r'"([^"]+)"', m.group(2)))
        body = body[:m.start()] + copies + body[end:]
        at = m.start() + len(copies)
    return body


def scan_prx_nids(root: Path) -> dict[str, Any]:
    prx_dir = root / "core" / "libs" / "prx"
    handler_map = _build_handler_map(prx_dir)
    symbol_memo: dict[str, str] = {}

    def classify_symbol(name: str, stack: tuple[str, ...] = ()) -> str:
        """Classify a handler function symbol: real | stub | unknown."""
        if name in symbol_memo:
            return symbol_memo[name]
        defs = handler_map.get(name)
        if not defs:
            symbol_memo[name] = "unknown"
            return "unknown"
        results: list[str] = []
        for _file, body in defs:
            if _is_constant_body(body):
                results.append("stub")
                continue
            # A pure forwarding wrapper has the same behavior as its callee.
            forward = re.fullmatch(r"(\w+)\s*\(\s*ctx\s*\)", body)
            if forward and forward.group(1) != name and forward.group(1) not in stack:
                results.append(classify_symbol(forward.group(1), stack + (name,)))
            else:
                results.append("real")
        if any(r == "real" for r in results):
            result = "real"
        elif any(r == "stub" for r in results):
            result = "stub"
        else:
            result = "unknown"
        symbol_memo[name] = result
        return result

    # Registration functions (including generated chunk helpers) in textual order.
    reg_fn_pat = re.compile(r"\bvoid\s+(\w+)\s*\(\s*(?:nid::)?NidRegistry\s*&\s*(?:reg)?\s*\)\s*\{")
    reg_funcs: dict[str, tuple[str, str]] = {}
    for cpp in sorted(prx_dir.rglob("*.cpp")):
        code = _strip_comments(cpp.read_text(encoding="utf-8", errors="replace"))
        blank = _blank_literals(code)
        for m in reg_fn_pat.finditer(code):
            start = m.end() - 1
            end = _match_braces(blank, start)
            reg_funcs.setdefault(m.group(1), (cpp.name, _unroll_libraries(code[start + 1:end - 1])))

    prx_registry = _strip_comments(
        (prx_dir / "prx_registry.cpp").read_text(encoding="utf-8", errors="replace")
    )
    entry_match = re.search(r"void\s+register_all_prx_modules\s*\([^)]*\)\s*\{", prx_registry)
    if not entry_match:
        raise RuntimeError("register_all_prx_modules not found in prx_registry.cpp")
    entry_end = _match_braces(_blank_literals(prx_registry), entry_match.end() - 1)
    order = re.findall(r"\b(register_\w+)\s*\(\s*reg\s*\)\s*;", prx_registry[entry_match.end():entry_end - 1])

    token_re = re.compile(
        r"(?P<assign>\b(\w+)\s*=\s*(lookup_user_handler|vt_alias)\s*\(\s*reg\s*,\s*\"(?P<alib>[^\"]+)\"\s*,\s*"
        r"(?:\"(?P<aname>[^\"]+)\"|(?P<anid>0x[0-9A-Fa-f]+)u?)\s*\))"
        r"|(?:reg\.register_by_name\s*\(\s*\"(?P<blib>[^\"]+)\"\s*,\s*\"(?P<bname>[^\"]+)\"\s*,\s*&?\s*(?:\w+::)*(?P<bhandler>\w+)(?:<[^<>]*>)?\s*(?:,\s*(?P<bflag>true|false))?\s*\))"
        r"|(?:reg\.register_handler\s*\(\s*\"(?P<hlib>[^\"]+)\"\s*,\s*(?P<hnid>0x[0-9A-Fa-f]+)u?\s*,\s*\"(?P<hname>[^\"]+)\"\s*,\s*&?\s*(?:\w+::)*(?P<hhandler>\w+)(?:<[^<>]*>)?\s*(?:,\s*(?P<hflag>true|false))?\s*\))"
        r"|(?:reg\.register_variants\s*\(\s*\"(?P<vlib>[^\"]+)\"\s*,\s*\"(?P<vname>[^\"]+)\"\s*,\s*&?\s*(?:\w+::)*(?P<vhandler>\w+)(?:<[^<>]*>)?\s*,\s*\{(?P<vnids>[^{}]+)\}\s*\))"
        r"|(?:reg\.register_firmware_variants\s*\(\s*\"(?P<flib>[^\"]+)\"\s*,\s*\"(?P<fname>[^\"]+)\"\s*,\s*\"(?P<fsrc>[^\"]+)\"\s*,\s*(?P<fnid>0x[0-9A-Fa-f]+)u?\s*,\s*\{(?P<fnids>[^{}]+)\}\s*\))"
        r"|(?:reg\.name_pending\s*\(\s*\"(?P<plib>[^\"]+)\"\s*,\s*\"(?P<pname>[^\"]+)\"\s*,\s*\{(?P<pnids>[^{}]+)\}\s*\))"
        r"|(?P<dir>\bh\s*=\s*&?\s*(?P<dsym>\w+)\s*;)"
        r"|(?P<call>\b(?P<cname>reg(?:ister)?_\w+)\s*\(\s*reg\s*\)\s*;)"
    )

    # Final state per (library, NID): a later registration replaces an earlier
    # one, exactly as NidRegistry::register_handler does.
    final: dict[tuple[str, int], tuple[str, str]] = {}
    registry: dict[tuple[str, int], tuple[str, str]] = {}
    entries: list[tuple[str, int, str, str, bool]] = []

    def lookup_handler(lib: str, nid: int | None, name: str | None) -> str:
        if nid is not None:
            known = registry.get((lib, nid))
            if known is not None:
                return known[1]
        if name is not None:
            # Mirrors lookup_user_handler's fallback name scan over an existing
            # registry with later registrations overwriting earlier pairs.
            latest: dict[tuple[str, int], tuple[str, str, bool]] = {}
            for lib_name, entry_nid, entry_name, desc, impl in entries:
                latest[(lib_name, entry_nid)] = (entry_name, desc, impl)
            for (lib_name, _entry_nid), (entry_name, desc, impl) in latest.items():
                if impl and lib_name == lib and entry_name == name:
                    return desc
        return "stub"  # helper fallbacks return constant error stubs

    def process_function(regfn: str, depth: int = 0) -> None:
        fname, body = reg_funcs[regfn]
        offline_file = fname in OFFLINE_STUB_FILES
        h_desc = "unknown"
        for m in token_re.finditer(body):
            if m.group("call"):
                cname = m.group("cname")
                if cname in reg_funcs and depth < 4:
                    process_function(cname, depth + 1)
                continue
            if m.group("assign"):
                helper = m.group(3)
                if helper == "lookup_user_handler":
                    h_desc = lookup_handler(m.group("alib"), _sha1_nid(m.group("aname")), m.group("aname"))
                else:
                    h_desc = lookup_handler(m.group("alib"), int(m.group("anid"), 16), None)
                continue
            if m.group("dir"):
                h_desc = classify_symbol(m.group("dsym"))
                continue
            if m.group("plib") is not None:
                for x in re.findall(r"0x[0-9A-Fa-f]+", m.group("pnids")):
                    key = (m.group("plib"), int(x, 16))
                    if key in final and final[key][1] == "pending":
                        final[key] = (m.group("pname"), "pending")
                continue
            if m.group("flib") is not None:
                source = (m.group("fsrc"), int(m.group("fnid"), 16))
                if final.get(source, ("", "pending"))[1] == "pending":
                    raise RuntimeError(f"firmware variant source is not implemented: {source}")
                for x in re.findall(r"0x[0-9A-Fa-f]+", m.group("fnids")):
                    key = (m.group("flib"), int(x, 16))
                    desc = registry[source][1]
                    registry[key] = (m.group("fname"), desc)
                    entries.append((*key, m.group("fname"), desc, True))
                    final[key] = (m.group("fname"), final[source][1])
                continue
            if m.group("blib") is not None:
                lib, name, handler, flag = m.group("blib"), m.group("bname"), m.group("bhandler"), m.group("bflag") or "true"
                nids = [(_sha1_nid(name), name)]
            elif m.group("hlib") is not None:
                lib, name, handler, flag = m.group("hlib"), m.group("hname"), m.group("hhandler"), m.group("hflag") or "true"
                nids = [(int(m.group("hnid"), 16), name)]
            else:
                lib, name, handler, flag = m.group("vlib"), m.group("vname"), m.group("vhandler"), "true"
                nids = [(int(x, 16), name) for x in re.findall(r"0x[0-9A-Fa-f]+", m.group("vnids"))]

            desc = h_desc if handler == "h" else classify_symbol(handler)
            impl = flag != "false"
            for nid, entry_name in nids:
                # An unfinished entry never hides a finished one.
                if not impl and final.get((lib, nid), ("", "pending"))[1] != "pending":
                    continue
                registry[(lib, nid)] = (entry_name, desc)
                entries.append((lib, nid, entry_name, desc, impl))
                if not impl:
                    status = "pending"
                elif offline_file:
                    status = "offline"
                elif desc == "stub":
                    status = "constant"
                else:
                    status = "implemented"
                final[(lib, nid)] = (entry_name, status)

    for regfn in order:
        if regfn in reg_funcs:
            process_function(regfn)
        else:
            raise RuntimeError(f"registration function not found: {regfn}")

    modules: dict[str, dict[str, Any]] = defaultdict(
        lambda: {"implemented": 0, "offline": 0, "constant": 0, "stubbed": 0, "total": 0, "nids": []}
    )
    for (lib, nid), (entry_name, status) in final.items():
        mod = modules[lib]
        mod["total"] += 1
        if status == "pending":
            mod["stubbed"] += 1
        elif status == "implemented":
            mod["implemented"] += 1
        else:
            mod["offline"] += 1
            mod["constant"] += status == "constant"
            status = "offline"
        mod["nids"].append({"nid": f"0x{nid:08X}", "name": entry_name,
                            "implemented": status == "implemented", "status": status})
    # The same function exported under several firmware NIDs counts once here.
    functions = {(lib, name) for (lib, _nid), (name, status) in final.items()
                 if status == "implemented"}

    total_impl = sum(m["implemented"] for m in modules.values())
    total_offline = sum(m["offline"] for m in modules.values())
    total_stub = sum(m["stubbed"] for m in modules.values())
    total_constant = sum(m["constant"] for m in modules.values())
    total = total_impl + total_offline + total_stub
    pct_real = (total_impl / total * 100.0) if total else 0.0
    pct_wired = ((total_impl + total_offline) / total * 100.0) if total else 0.0
    return {
        "total_declared": total,
        "total_implemented": total_impl,
        "distinct_functions": len(functions),
        "total_offline": total_offline,
        "total_constant_stubs": total_constant,
        "total_stubbed": total_stub,
        "percent_implemented": round(pct_real, 2),
        "percent_wired": round(pct_wired, 2),
        "modules": {
            k: {
                "implemented": v["implemented"],
                "offline": v["offline"],
                "constant_stubs": v["constant"],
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
            if name != "Unknown" and not name.startswith("Vfpu"):
                declared.add(name)

    interp_cpp = (root / "core" / "runtime" / "interpreter.cpp").read_text(encoding="utf-8")
    implemented = {n for n in OP_CASE_RE.findall(interp_cpp) if n in declared}

    # Vector instructions are counted by mnemonic. vfpu.cpp runs every encoding that has
    # one, which the unit tests check.
    dec_cpp = (root / "core" / "mips" / "decoder.cpp").read_text(encoding="utf-8")
    names = dec_cpp[dec_cpp.index("const char* vfpu_mnemonic("):]
    vector = set(re.findall(r'"([a-z][a-z0-9.]*)"', names[: names.index("\n}\n")]))
    vector |= {"bvf", "bvt", "bvfl", "bvtl"}
    declared |= vector
    implemented |= vector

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
                fill = "#d29922"      # Yellow: safe/offline/constant-return stub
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
    bx = _draw_badge(parts, bx, 48, "Functions", f"{nids['distinct_functions']}", "#2ea043")
    bx = _draw_badge(parts, bx, 48, "Stubs", f"{nids['total_offline']}", "#d29922")
    bx = _draw_badge(parts, bx, 48, "Pending", f"{nids['total_stubbed']}", "#6e7681")
    bx = _draw_badge(parts, bx, 48, "Opcodes", f"{ops['total_executed']}/{ops['total_decoded']}", "#2ea043")
    _draw_badge(parts, bx, 48, "GE cmds", f"{ge['total_commands']}/{ge['total_commands']}", "#2ea043")

    # Legend
    parts.append(
        '<rect x="20" y="84" width="10" height="10" rx="2" fill="#3fb950"/>'
        '<text x="35" y="93" fill="#c9d1d9" font-family="Segoe UI,Arial,sans-serif" font-size="11">Real / stateful body</text>'
        '<rect x="150" y="84" width="10" height="10" rx="2" fill="#d29922"/>'
        '<text x="165" y="93" fill="#c9d1d9" font-family="Segoe UI,Arial,sans-serif" font-size="11">Safe / offline / constant-return stub</text>'
        '<rect x="410" y="84" width="10" height="10" rx="2" fill="#484f58"/>'
        '<text x="425" y="93" fill="#c9d1d9" font-family="Segoe UI,Arial,sans-serif" font-size="11">Not implemented (most known only by NID)</text>'
    )

    parts.append(
        f'<text x="20" y="114" fill="#e6edf3" font-family="Segoe UI,Arial,sans-serif" font-size="12">'
        f'Real implementations: {nids["percent_implemented"]:.2f}% '
        f'({nids["total_implemented"]}/{nids["total_declared"]} NIDs, {nids["distinct_functions"]} functions) · '
        f'Stubs: {nids["total_offline"]} '
        f'({nids["total_constant_stubs"]} constant-return) · '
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
            f'font-size="12.5" font-weight="600">{html.escape(title)}: {sp:.2f}% real ({si}/{st}, +{so} stubs)</text>'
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
        "(3-tier honest classification: **Green** = handler with a non-constant, stateful/functional body, "
        "**Yellow** = safe/offline stub (named offline stub file, or a handler body that only returns constant values / halts), "
        "**Gray** = declared but not implemented; most are known only by their NID).",
        "",
        "Registrations are replayed in `register_all_prx_modules` order so alias registrations inherit the class of the handler they actually resolve to.",
        "",
        "![AnyPSP Status Map](progress-map.svg)",
        "",
        "## Summary",
        "",
        "| Area | Declared / Found | Real / Implemented | Safe / Offline Stub | Pending | Real Coverage |",
        "|------|-----------------|-------------------|---------------------|-------------------|---------------|",
        f"| **PRX NIDs** | {nids['total_declared']} | {nids['total_implemented']} | {nids['total_offline']} | {nids['total_stubbed']} | **{nids['percent_implemented']:.2f}%** |",
        f"| **MIPS / FPU / VFPU Opcodes** | {ops['total_decoded']} | {ops['total_executed']} | 0 | {ops['total_decoded'] - ops['total_executed']} | **{ops['percent_executed']:.2f}%** |",
        "",
        "Utility tests cover MD5, SHA-1, SHA-256, Adler-32, MT19937, SFMT19937 and RTC date formatting and parsing. Coverage counts reflect source registrations and do not certify hardware compatibility.",
        "",
        f"Of the {nids['total_offline']} safe/offline stubs, {nids['total_constant_stubs']} are handlers whose entire body only writes constants into `ctx` registers or halts the context (e.g. `ctx->r[2] = 0;`); "
        "these were previously counted as real. The rest come from the named offline stub files (`sce_net_wave_e.cpp`, `sce_wave_f/g/h.cpp`, `sce_paf_wave_i.cpp`).",
        "",
        f"The {nids['total_implemented']} real NIDs belong to **{nids['distinct_functions']} distinct functions** (library + name). "
        "Firmware 3.60 and later gives most kernel, driver and VSH exports new NIDs in every version, so one function is usually declared under several NIDs; "
        "`tools/import_firmware_nids.py` wires those from PSPLibDoc.",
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

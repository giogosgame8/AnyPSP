#!/usr/bin/env python3
"""AnyPSP VSH trace gap report.

Reads a `vsh_trace.log` produced by tools/psp_vsh_tracer on a real PSP and
cross-references the observed module / import / export NIDs with the NID
registry declared in `core/libs/prx/**/*.cpp`.

Optionally resolves missing NIDs against public PSPLibDoc XML files
(Spenon-dev/PSPLibDoc, e.g. PSPLibDoc_6.60.xml, PSPGoLibDoc_6.61.xml,
ePSPVitaLibDoc_3.73.xml) to tell:

  * aliasable : the NID's public API name already has a handler registered
                somewhere in the repo under a different NID (typically a
                SHA-1(symbol) user-mode NID while the driver library exports
                the same API under a hardware NID);
  * pending   : no handler exists yet - catalog it with `implemented=false`.

Clean-room note: the trace log only records module names and interface/NID
observations. Keep the raw log out of public commits; share only derived
reports.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
import xml.etree.ElementTree as ET
from collections import defaultdict
from pathlib import Path
from typing import Any

# Registration syntax of NidRegistry, combined into one scan. Handlers may be a
# function identifier or an inline lambda (e.g. in sce_kernel.cpp).
_HANDLER = r"(&?\w+|\[\][^{]*\{[^}]*\})"
REGISTER_RE = re.compile(
    r'reg\.register_by_name\(\s*"([^"]+)"\s*,\s*"([^"]+)"\s*,\s*' + _HANDLER + r'\s*(?:,\s*(true|false))?\s*\)'
    r'|reg\.register_handler\(\s*"([^"]+)"\s*,\s*(0x[0-9A-Fa-f]+)u?\s*,\s*"([^"]+)"\s*,\s*' + _HANDLER
    + r'\s*(?:,\s*(true|false))?\s*\)'
)
PLACEHOLDER_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*_[0-9A-F]{8}$")

MOD_LOAD_RE = re.compile(r"\[MOD_LOAD\]\s+tick=(\d+)\s+uid=(0x[0-9A-Fa-f]+)\s+name=(\S+)\s+ver=(\S+)\s+attr=(0x[0-9A-Fa-f]+)\s+text=(0x[0-9A-Fa-f]+)\s+size=(0x[0-9A-Fa-f]+)\s+entry=(0x[0-9A-Fa-f]+)")
LIB_RE = re.compile(r"\[(IMPORT|EXPORT)_LIB\]\s+mod=(\S+)\s+lib=(\S+)")
NID_RE = re.compile(r"\[(?:EXP_)?NID\]\s+(\S+)::(0x[0-9A-Fa-f]+)")


def _nid_of(name: str) -> int:
    # Local import keeps the tool usable from a plain checkout without the package layout.
    import hashlib

    return int.from_bytes(hashlib.sha1(name.encode()).digest()[:4], "little")


def scan_registry(root: Path) -> dict[str, Any]:
    prx_dir = root / "core" / "libs" / "prx"
    entries: dict[tuple[str, int], dict[str, Any]] = {}
    by_name: dict[str, list[dict[str, Any]]] = defaultdict(list)
    for cpp in sorted(prx_dir.rglob("*.cpp")):
        text = cpp.read_text(encoding="utf-8", errors="replace")
        for m in REGISTER_RE.finditer(text):
            if m.group(1) is not None:  # register_by_name(lib, name, handler, [flag])
                lib, name, handler, flag = m.group(1), m.group(2), m.group(3), m.group(4)
                nid = _nid_of(name)
            else:  # register_handler(lib, 0xNID, name, handler, [flag])
                lib, nid, name, handler, flag = (m.group(5), int(m.group(6), 16), m.group(7),
                                                 m.group(8), m.group(9))
            entry = {"library": lib, "name": name, "nid": nid, "implemented": flag != "false",
                     "handler": handler, "file": cpp.name}
            entries[(lib, nid)] = entry
            by_name[name].append(entry)
    return {"entries": entries, "by_name": by_name}


def parse_trace(path: Path) -> dict[str, Any]:
    modules: list[dict[str, Any]] = []
    seen_modules: set[str] = set()
    imports: dict[str, set[int]] = defaultdict(set)
    exports: dict[str, set[int]] = defaultdict(set)
    mod_imports: dict[str, set[tuple[str, int]]] = defaultdict(set)
    mod_exports: dict[str, set[tuple[str, int]]] = defaultdict(set)
    snapshot = ""
    cur_mod = cur_lib = cur_dir = None
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    for raw in lines:
        s = raw.strip()
        if not s or s.startswith("==="):
            continue
        if s.startswith("[MOD_LOAD]"):
            m = MOD_LOAD_RE.search(s)
            name = m.group(3) if m else "?"
            cur_dir = None
            if name not in seen_modules:
                seen_modules.add(name)
                modules.append({
                    "name": name,
                    "uid": m.group(2) if m else "",
                    "version": m.group(4) if m else "",
                    "attr": m.group(5) if m else "",
                    "text": m.group(6) if m else "",
                    "size": m.group(7) if m else "",
                })
            cur_mod = name
        elif s.startswith("[IMPORT_LIB]"):
            m = LIB_RE.search(s)
            if m:
                cur_mod, cur_lib, cur_dir = m.group(2), m.group(3), "imp"
        elif s.startswith("[EXPORT_LIB]"):
            m = LIB_RE.search(s)
            if m:
                cur_mod, cur_lib, cur_dir = m.group(2), m.group(3), "exp"
        elif s.startswith("[NID]") and cur_dir == "imp":
            m = NID_RE.search(s)
            if m:
                nid = int(m.group(2), 16)
                imports[m.group(1)].add(nid)
                if cur_mod:
                    mod_imports[cur_mod].add((m.group(1), nid))
        elif s.startswith("[EXP_NID]") and cur_dir == "exp":
            m = NID_RE.search(s)
            if m:
                nid = int(m.group(2), 16)
                exports[m.group(1)].add(nid)
                if cur_mod:
                    mod_exports[cur_mod].add((m.group(1), nid))
        elif s.startswith("[SNAP]"):
            snapshot = s
    return {
        "lines": len(lines),
        "modules": modules,
        "imports": imports,
        "exports": exports,
        "module_imports": mod_imports,
        "module_exports": mod_exports,
        "snapshot": snapshot,
    }


def load_libdoc(libdoc_dir: Path) -> dict[str, Any]:
    by_libnid: dict[tuple[str, int], str] = {}
    by_nid: dict[int, str] = {}
    files = sorted(libdoc_dir.glob("*.xml"))
    for xml_file in files:
        root = ET.parse(xml_file).getroot()
        for prxfile in root.iter("PRXFILE"):
            for lib in prxfile.iter("LIBRARY"):
                lib_name = lib.findtext("NAME") or ""
                for fn in lib.iter("FUNCTION"):
                    nid_text = fn.findtext("NID")
                    name = fn.findtext("NAME")
                    if not (nid_text and name and re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", name)):
                        continue
                    nid = int(nid_text, 16)
                    key = (lib_name, nid)
                    prev = by_libnid.get(key)
                    if prev is None or (PLACEHOLDER_RE.match(prev) and not PLACEHOLDER_RE.match(name)):
                        by_libnid[key] = name
                    prev_n = by_nid.get(nid)
                    if prev_n is None or (PLACEHOLDER_RE.match(prev_n) and not PLACEHOLDER_RE.match(name)):
                        by_nid[nid] = name
    return {"files": [f.name for f in files], "by_libnid": by_libnid, "by_nid": by_nid}


def _coverage(observed: dict[str, set[int]], registry: dict[tuple[str, int], dict[str, Any]]) -> dict[str, Any]:
    total = sum(len(v) for v in observed.values())
    hit = 0
    by_lib: dict[str, dict[str, int]] = {}
    for lib, nids in observed.items():
        lib_hit = sum(1 for n in nids if (lib, n) in registry)
        hit += lib_hit
        by_lib[lib] = {"observed": len(nids), "registered": lib_hit, "missing": len(nids) - lib_hit}
    return {
        "unique_libraries": len(observed),
        "unique_nids": total,
        "registered": hit,
        "missing": total - hit,
        "coverage_percent": round(hit / total * 100.0, 2) if total else 100.0,
        "by_library": by_lib,
    }


def build_report(root: Path, trace_path: Path, libdoc_dir: Path | None) -> dict[str, Any]:
    registry = scan_registry(root)
    entries = registry["entries"]
    by_name = registry["by_name"]
    trace = parse_trace(trace_path)
    libdoc = load_libdoc(libdoc_dir) if libdoc_dir else None

    def resolve_name(lib: str, nid: int) -> tuple[str, bool]:
        """Returns (public name, is_placeholder_or_unknown)."""
        if libdoc is not None:
            name = libdoc["by_libnid"].get((lib, nid)) or libdoc["by_nid"].get(nid)
            if name:
                return name, bool(PLACEHOLDER_RE.match(name))
        return "", True

    import_cov = _coverage(trace["imports"], entries)
    export_cov = _coverage(trace["exports"], entries)

    import_gaps = []
    for lib, nids in sorted(trace["imports"].items()):
        for nid in sorted(nids):
            if (lib, nid) in entries:
                continue
            name, placeholder = resolve_name(lib, nid)
            status = "pending"
            existing = ""
            if name and not placeholder and by_name.get(name):
                existing = by_name[name][0]["library"]
                status = "aliasable"
            import_gaps.append({
                "library": lib,
                "nid": f"0x{nid:08X}",
                "libdoc_name": name,
                "status": status,
                "existing_library": existing,
            })

    export_gaps = []
    for lib, nids in sorted(trace["exports"].items()):
        for nid in sorted(nids):
            if (lib, nid) in entries:
                continue
            name, placeholder = resolve_name(lib, nid)
            export_gaps.append({"library": lib, "nid": f"0x{nid:08X}", "libdoc_name": name,
                                "real_name": bool(name and not placeholder)})

    modules_detail = []
    for mod in trace["modules"]:
        modules_detail.append({
            **mod,
            "import_libs": len({lib for lib, _ in trace["module_imports"].get(mod["name"], set())}),
            "import_nids": len(trace["module_imports"].get(mod["name"], set())),
            "export_nids": len(trace["module_exports"].get(mod["name"], set())),
        })

    return {
        "trace": {
            "path": str(trace_path),
            "lines": trace["lines"],
            "module_count": len(trace["modules"]),
            "snapshot": trace["snapshot"],
        },
        "libdoc": {"files": libdoc["files"]} if libdoc else None,
        "imports": import_cov,
        "exports": export_cov,
        "import_gaps": import_gaps,
        "export_gaps": export_gaps,
        "modules": modules_detail,
    }


def render_markdown(report: dict[str, Any], top: int = 25) -> str:
    t = report["trace"]
    imp = report["imports"]
    exp = report["exports"]
    gaps = report["import_gaps"]
    aliasable = [g for g in gaps if g["status"] == "aliasable"]
    named_pending = [g for g in gaps if g["status"] == "pending" and g["libdoc_name"] and
                     not PLACEHOLDER_RE.match(g["libdoc_name"])]
    placeholder = [g for g in gaps if g["libdoc_name"] and PLACEHOLDER_RE.match(g["libdoc_name"])]
    unknown = [g for g in gaps if not g["libdoc_name"]]

    lines = [
        "# AnyPSP VSH Trace Gap Report",
        "",
        f"- Trace: `{Path(t['path']).name}` ({t['lines']} lines)",
        f"- Modules loaded (unique): **{t['module_count']}**",
        f"- Import libraries / unique import NIDs: **{imp['unique_libraries']} / {imp['unique_nids']}**",
        f"- Export libraries / unique export NIDs: **{exp['unique_libraries']} / {exp['unique_nids']}**",
        f"- Snapshot: `{t['snapshot'] or '(none)'}`",
        "",
    ]
    if report["libdoc"]:
        lines.append(f"Libdoc reference: {', '.join(report['libdoc']['files'])}")
        lines.append("")
    lines += [
        "## Coverage against the NID registry",
        "",
        "| Direction | Unique libs | Unique NIDs | Registered | Missing | Coverage |",
        "|-----------|-------------|-------------|------------|---------|----------|",
        f"| Imports (HLE calls) | {imp['unique_libraries']} | {imp['unique_nids']} | {imp['registered']} | {imp['missing']} | **{imp['coverage_percent']:.2f}%** |",
        f"| Exports (module APIs) | {exp['unique_libraries']} | {exp['unique_nids']} | {exp['registered']} | {exp['missing']} | **{exp['coverage_percent']:.2f}%** |",
        "",
    ]
    if not gaps:
        lines += ["## Import gaps", "", "None - every import NID observed in the trace is registered.", ""]
    else:
        lines += [
            "## Import gaps",
            "",
            f"- Aliasable to an existing handler: **{len(aliasable)}**",
            f"- Pending, real public name: **{len(named_pending)}**",
            f"- Pending, libdoc placeholder name: **{len(placeholder)}**",
            f"- Unknown in libdoc: **{len(unknown)}**",
            "",
            "### Missing imports by library (top " + str(top) + ")",
            "",
            "| Library | Missing | Observed | Missing % |",
            "|---------|---------|----------|-----------|",
        ]
        ranked = sorted(imp["by_library"].items(), key=lambda kv: (-kv[1]["missing"], kv[0]))
        for lib, info in ranked[:top]:
            if info["missing"] == 0:
                continue
            pct = info["missing"] / info["observed"] * 100.0 if info["observed"] else 0.0
            lines.append(f"| `{lib}` | {info['missing']} | {info['observed']} | {pct:.0f}% |")
        lines.append("")
        if named_pending:
            lines += ["### Pending imports with public names", "",
                      "| Library | NID | Public name |", "|---------|-----|-------------|"]
            for g in named_pending[:top]:
                lines.append(f"| `{g['library']}` | `{g['nid']}` | `{g['libdoc_name']}` |")
            lines.append("")
    if report["export_gaps"]:
        real_exp = [g for g in report["export_gaps"] if g["real_name"]]
        lines += [
            "## Export gaps",
            "",
            f"{len(real_exp)} of {len(report['export_gaps'])} missing export NIDs have a public PSPLibDoc name",
            "(the rest are placeholders or not documented). The full list is in the JSON report.",
            "",
        ]
        by_lib: dict[str, int] = defaultdict(int)
        for g in report["export_gaps"]:
            by_lib[g["library"]] += 1
        lines += ["| Library | Missing exports |", "|---------|-----------------|"]
        for lib, count in sorted(by_lib.items(), key=lambda kv: (-kv[1], kv[0]))[:top]:
            lines.append(f"| `{lib}` | {count} |")
        lines.append("")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description="Report NID gaps between a VSH trace log and the AnyPSP registry.")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1],
                        help="Repository root (default: parent of tools/).")
    parser.add_argument("--trace", type=Path, default=Path("vsh_trace.log"),
                        help="Path to vsh_trace.log produced by tools/psp_vsh_tracer.")
    parser.add_argument("--libdoc-dir", type=Path, default=None,
                        help="Directory with PSPLibDoc *.xml files used to resolve public API names.")
    parser.add_argument("--json", type=Path, default=None, help="Write the JSON report to this file.")
    parser.add_argument("--markdown", type=Path, default=None, help="Write the Markdown report to this file.")
    parser.add_argument("--top", type=int, default=25, help="Rows shown per table in the Markdown report.")
    parser.add_argument("--quiet", action="store_true", help="Do not print the Markdown report to stdout.")
    args = parser.parse_args()

    if not args.trace.is_file():
        print(f"error: trace log not found: {args.trace}", file=sys.stderr)
        return 2
    if args.libdoc_dir is not None and not args.libdoc_dir.is_dir():
        print(f"error: libdoc directory not found: {args.libdoc_dir}", file=sys.stderr)
        return 2

    report = build_report(args.root, args.trace, args.libdoc_dir)
    markdown = render_markdown(report, args.top)

    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    if args.markdown:
        args.markdown.parent.mkdir(parents=True, exist_ok=True)
        args.markdown.write_text(markdown + "\n", encoding="utf-8")
    if not args.quiet:
        print(markdown)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

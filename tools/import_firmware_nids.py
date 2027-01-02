#!/usr/bin/env python3
"""Generate core/libs/prx/sceFirmwareNids/sce_firmware_nids.cpp.

Sony gave most kernel, driver and VSH exports new random NIDs in every
firmware from 3.60 on, so one function appears under many NIDs. The PSPLibDoc
database lists which NIDs belong to which name in each firmware. This tool
reads one or more PSPLibDoc checkouts and

* points every NID whose name already has a functional handler in AnyPSP at
  that handler (``register_firmware_variants``), and
* gives the remaining raw ``Library_XXXXXXXX`` entries their public name while
  leaving them unimplemented (``name_pending``).

It never makes a NID, a name or a behaviour up: a pair that the databases do
not name, or name in conflicting ways, is left alone. Two names conflict unless
one of them hashes to the NID, which proves it.

The result of the last run is read as well, because the databases change:
what it says stays until every database that names the NID says something else.

Usage: python3 tools/import_firmware_nids.py <PSPLibDoc checkout>...
"""

from __future__ import annotations

import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import progress  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "core/libs/prx/sceFirmwareNids/sce_firmware_nids.cpp"

LIBRARY_RE = re.compile(r"<LIBRARY>\s*<NAME>([^<]*)</NAME>(.*?)</LIBRARY>", re.S)
VARIANTS_RE = re.compile(
    r'register_firmware_variants\("([^"]+)", "([^"]+)", "([^"]+)", 0x([0-9A-F]+)u, \{([^}]*)\}\)')
REMOVED_RE = re.compile(r'register_handler\("([^"]+)", 0x([0-9A-F]+)u, "([^"]+)", &no_behavior, false\)')
NAMED_RE = re.compile(r'name_pending\("([^"]+)", "([^"]+)", \{([^}]*)\}\)')
FUNCTION_RE = re.compile(
    r"<(?:FUNCTION|VARIABLE)>\s*<NID>0x([0-9A-Fa-f]+)</NID>\s*<NAME>([^<]*)</NAME>", re.S)
PLACEHOLDER_RE = re.compile(r"_[0-9A-Fa-f]{8}$|unk|^\s*$|[\s\"\\]", re.I)

# Functions whose handler lives under another library's name but is the same
# routine: the C library copies that several modules export.
SHARED_LIBC = {
    "memcpy", "memset", "memcmp", "memmove", "strlen", "strcmp", "strncmp",
    "strcpy", "strncpy", "strcat", "strncat", "strchr", "strrchr", "strstr",
}

# Libraries of custom firmware: no source says that these are the firmware's functions of the same name.
NOT_FIRMWARE = {"guglue"}

# uOFW (mediaman.c, 6.60) has this beside sceUmdRegisterReplaceCallBack (3748C4DB) as a function of its own, without
# a known name. psplibdoc gives both that name.
# CC31DEAD gives the size of a memory block there (sysmem/memory.c); two of the databases call it sceKernelMemset.
WRONG_NAME = {("sceUmd", 0x76D356F9), ("SysMemForKernel", 0xCC31DEAD)}

# PSPLibDoc's name disagrees with both uOFW and PRO CFW, which call the 6.60
# export sceCodecSetHeadphoneVolume.
DISPUTED = {("sceCodec_driver", "sceCodecInputSetAlcTime")}


def read_names(roots: list[Path]) -> dict[tuple[str, int], Counter]:
    names: dict[tuple[str, int], Counter] = defaultdict(Counter)
    for root in roots:
        for path in sorted(root.rglob("*.xml")):
            text = path.read_text(encoding="utf-8", errors="replace")
            for lib in LIBRARY_RE.finditer(text):
                for nid, name in FUNCTION_RE.findall(lib.group(2)):
                    if not PLACEHOLDER_RE.search(name):
                        names[(lib.group(1), int(nid, 16))][name] += 1
    return names


def read_last_run() -> tuple[dict, dict]:
    """Names that the last run gave: with the function they point to, and without one."""
    text = OUT.read_text(encoding="utf-8") if OUT.exists() else ""
    each = lambda ids: [int(nid, 16) for nid in re.findall(r"0x([0-9A-F]+)u", ids)]
    wired = {(lib, nid): (name, (src, int(src_nid, 16)))
             for lib, name, src, src_nid, ids in VARIANTS_RE.findall(text) for nid in each(ids)}
    named = {(lib, nid): name for lib, name, ids in NAMED_RE.findall(text) for nid in each(ids)}
    named |= {(lib, int(nid, 16)): name for lib, nid, name in REMOVED_RE.findall(text)}
    return wired, named


def agreed_name(nid: int, seen: Counter) -> str | None:
    """The one name of the databases, or the one that the NID proves."""
    if len(seen) == 1:
        return next(iter(seen))
    return next((name for name in seen if progress._sha1_nid(name) == nid), None)


def registered_later() -> set[tuple[str, int]]:
    """What register_all_prx_modules adds after this tool's list, which therefore cannot point there."""
    prx = ROOT / "core/libs/prx"
    registry = (prx / "prx_registry.cpp").read_text(encoding="utf-8")
    after = registry.rsplit("register_sce_firmware_nids(reg);", 1)[1]
    later: set[tuple[str, int]] = set()
    for function in re.findall(r"(register_\w+)\(reg\);", after):
        for path in prx.rglob("*.cpp"):
            body = re.search(rf"void {function}\(nid::NidRegistry& reg\) \{{(.*?)\n\}}", path.read_text(encoding="utf-8"), re.S)
            for lib, ids in re.findall(r'reg\.register_\w+\("([^"]+)",(.*?)\);', body.group(1) if body else "", re.S):
                later |= {(lib, int(nid, 16)) for nid in re.findall(r"0x([0-9A-Fa-f]+)u", ids)}
    return later


def chunked(ids: list[int]) -> str:
    return ", ".join(f"0x{i:08X}u" for i in sorted(ids))


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    names = read_names([Path(p) for p in sys.argv[1:]])
    last_wired, last_named = read_last_run()

    # Classify the tree without this tool's own output.
    if OUT.exists():
        OUT.write_text(render([], [], []), encoding="utf-8")
    modules = progress.scan_prx_nids(ROOT)["modules"]
    status: dict[tuple[str, int], tuple[str, str]] = {}
    real: dict[tuple[str, str], int] = {}
    later = registered_later()
    for lib, mod in modules.items():
        for e in mod["nids"]:
            nid = int(e["nid"], 16)
            status[(lib, nid)] = (e["name"], e["status"])
            if e["status"] != "implemented" or (lib, nid) in later:
                continue
            # Prefer the NID that is the hash of the name, then the lowest.
            key = (lib, e["name"])
            own = progress._sha1_nid(e["name"])
            if key not in real or nid == own or (real[key] != own and nid < real[key]):
                real[key] = nid

    by_name: dict[str, tuple[str, int]] = {}
    for (lib, name), nid in sorted(real.items(), key=lambda kv: (kv[0][0].endswith("_driver"), kv[0])):
        by_name.setdefault(name, (lib, nid))

    aliases: dict[tuple[str, str, str, int], list[int]] = defaultdict(list)
    pending: dict[tuple[str, str], list[int]] = defaultdict(list)
    skipped = Counter()
    corrected: list[str] = []
    removed: list[tuple[str, int, str]] = []  # known only from this list, and without the function it once had
    fixed = {(lib, name): (lib, nid) for (lib, nid), (name, state) in status.items() if state == "offline"}

    def source(lib: str, name: str) -> tuple[str, int] | None:
        if (lib, name) in real:
            return lib, real[(lib, name)]
        if name in SHARED_LIBC and ("SysclibForKernel", name) in real:
            return "SysclibForKernel", real[("SysclibForKernel", name)]
        # sce* names are global: the user, kernel and driver exports of one name
        # are the same routine. VSH bridge exports forward to the sce* function
        # that has the rest of their name.
        if name.startswith("sce") and name in by_name:
            return by_name[name]
        if lib.startswith("sceVshBridge") and name.startswith("vsh"):
            return by_name.get(name) or by_name.get("sce" + name[3:])
        return None

    for lib, nid in sorted(names.keys() | last_wired.keys() | last_named.keys()):
        old_name, state = status.get((lib, nid), ("", "absent"))
        if state == "implemented" or (lib, nid) in WRONG_NAME:
            continue
        seen = names.get((lib, nid), Counter())
        last, last_src = last_wired.get((lib, nid)) or (last_named.get((lib, nid)), None)
        name = agreed_name(nid, seen)
        if last and (not seen or (name is None and last in seen)):
            name = last
        if name is None:
            skipped["conflicting names"] += 1
            continue
        if (lib, name) in DISPUTED:
            skipped["disputed name"] += 1
            continue
        src = source(lib, name)
        if last_src and name == last and status.get(last_src, ("", "pending"))[1] != "pending" and last_src not in later:
            src = last_src  # also a function that only gives a fixed answer
        if last_src and name != last:
            src = src or fixed.get((lib, name))
            corrected.append(f"{lib} {nid:08X}: {last} -> {name}{'' if src else ', without behavior'}")
        if src:
            aliases[(lib, name, *src)].append(nid)
        elif state == "pending":
            if old_name != name:
                pending[(lib, name)].append(nid)
        elif last:
            removed.append((lib, nid, name))
        elif state == "absent":
            skipped["named, no handler, not declared"] += 1

    # Stubs of a function that has a functional handler under another NID.
    for (lib, nid), (name, state) in status.items():
        seen_above = (lib, nid) in names or (lib, nid) in last_wired or (lib, nid) in last_named
        if state == "offline" and not seen_above and lib not in NOT_FIRMWARE and (src := source(lib, name)):
            aliases[(lib, name, *src)].append(nid)

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_text(render(sorted(aliases.items()), sorted(pending.items()), removed), encoding="utf-8")
    print(f"{sum(map(len, aliases.values()))} NIDs of {len(aliases)} functions wired, "
          f"{sum(map(len, pending.values()))} NIDs of {len(pending)} functions named")
    for line in corrected:
        print(f"corrected {line}")
    for why, count in skipped.items():
        print(f"skipped {count}: {why}")
    return 0


def render(aliases, pending, removed) -> str:
    out = [
        "// Generated by tools/import_firmware_nids.py from PSPLibDoc. Do not edit.",
        "//",
        "// The same export under the NIDs that other firmware versions gave it.",
        '#include "libs/prx/prx_registry.hpp"',
        '#include "runtime/cpu_context.hpp"',
        "",
        "namespace anypsp::prx {",
        "",
    ]
    lines = [
        f'    reg.register_firmware_variants("{lib}", "{name}", "{src}", 0x{nid:08X}u, {{{chunked(ids)}}});'
        for (lib, name, src, nid), ids in aliases
    ]
    lines += [f'    reg.name_pending("{lib}", "{name}", {{{chunked(ids)}}});'
              for (lib, name), ids in pending]
    lines += [f'    reg.register_handler("{lib}", 0x{nid:08X}u, "{name}", &no_behavior, false);' for lib, nid, name in removed]
    out += ["static void no_behavior(CpuContext* ctx) { ctx->r[2] = 0x8002013Cu; }", ""] if removed else []
    chunks = [lines[i:i + 400] for i in range(0, len(lines), 400)]
    for i, chunk in enumerate(chunks):
        out += [f"static void reg_firmware_{i}(nid::NidRegistry& reg) {{", *chunk, "}", ""]
    out.append("void register_sce_firmware_nids(nid::NidRegistry& reg) {")
    out += [f"    reg_firmware_{i}(reg);" for i in range(len(chunks))]
    if not chunks:
        out.append("    (void)reg;")
    out += ["}", "", "} // namespace anypsp::prx", ""]
    return "\n".join(out)


if __name__ == "__main__":
    raise SystemExit(main())

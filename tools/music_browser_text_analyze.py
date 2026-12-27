#!/usr/bin/env python3
"""Analyze a local MBTX browser text capture and its matching interface log.

The control-flow walk is conservative. It does not infer a function's ABI or
semantics, and indirect targets and data embedded in text require inspection.
"""

import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
import struct
import subprocess
import tempfile

HEADER = struct.Struct("<8I")
MAGIC = 0x5854424D
MODULE = re.compile(r"^\[MOD_LOAD\].*?uid=0x([\da-fA-F]+).*?name=(\S+).*?text=0x([\da-fA-F]+).*?size=0x([\da-fA-F]+)")
EXPORT = re.compile(r"^\[EXP_OFFSET\]\s+mod=(\S+)\s+lib=(\S+)\s+nid=0x([\da-fA-F]{8})\s+offset=0x([\da-fA-F]{8})")
BROWSER_NAMES = {"music_browser", "music_browser_module"}


def read_capture(path):
    data = path.read_bytes()
    if len(data) < HEADER.size:
        raise ValueError("Truncated capture header")
    magic, version, devkit, base, size, uid, module_version, reserved = HEADER.unpack_from(data)
    if magic != MAGIC or version != 1 or reserved:
        raise ValueError("Unsupported capture format")
    if not size or size > 2 * 1024 * 1024 or len(data) != HEADER.size + size or base + size > 0x100000000:
        raise ValueError("Invalid text size or address")
    return {"devkit": devkit, "base": base, "size": size, "uid": uid,
            "module_version": module_version}, data[HEADER.size:]


def matching_exports(lines, header):
    active = found = False
    exports = defaultdict(set)
    for raw in lines:
        line = raw.strip()
        if m := MODULE.match(line):
            uid, name, base, size = m.groups()
            active = (name in BROWSER_NAMES and int(uid, 16) == header["uid"]
                      and int(base, 16) == header["base"] and int(size, 16) == header["size"])
            found |= active
        elif active and (m := EXPORT.match(line)):
            mod, lib, nid, offset = m.groups()
            if mod in BROWSER_NAMES and lib == "music_browser":
                offset = int(offset, 16)
                if offset % 4 or offset >= header["size"]:
                    raise ValueError("Export offset outside aligned text")
                exports[offset].add(nid.upper())
    if not found:
        raise ValueError("No matching browser module in log")
    return exports


def walk(text, base, start, limit=4096):
    """Follow direct branches within text, treating calls as separate functions."""
    seen, visited, calls, tails, indirect = set(), set(), set(), set(), set()
    todo = [start]
    truncated = False
    size = len(text)

    def valid(offset):
        return 0 <= offset <= size - 4 and offset % 4 == 0

    def word(offset):
        return struct.unpack_from("<I", text, offset)[0]

    while todo:
        pc = todo.pop()
        if not valid(pc) or pc in visited:
            continue
        if len(visited) >= limit:
            truncated = True
            break
        visited.add(pc)
        seen.add(pc)
        ins = word(pc)
        op, rs, rt, funct = ins >> 26, (ins >> 21) & 31, (ins >> 16) & 31, ins & 63
        if op in (2, 3):
            if valid(pc + 4):
                seen.add(pc + 4)
            address = ((base + pc + 4) & 0xF0000000) | ((ins & 0x03FFFFFF) << 2)
            target = address - base
            if op == 3:
                calls.add(target if valid(target) else f"0x{address:08X}")
                todo.append(pc + 8)
            elif valid(target):
                # A jump may be a local branch or a tail call. Keep both facts.
                tails.add(target)
                todo.append(target)
            else:
                tails.add(f"0x{address:08X}")
        elif op == 0 and funct in (8, 9):
            if valid(pc + 4):
                seen.add(pc + 4)
            if funct == 9:
                indirect.add(f"call:r{rs}")
                todo.append(pc + 8)
            elif rs != 31:
                indirect.add(f"jump:r{rs}")
        elif (op in (4, 5, 6, 7, 20, 21, 22, 23)
              or (op == 1 and rt in (0, 1, 2, 3, 16, 17, 18, 19))
              or (op in (16, 17, 18) and rs == 8)):
            if valid(pc + 4):
                seen.add(pc + 4)
            imm = ins & 0xFFFF
            if imm & 0x8000:
                imm -= 0x10000
            target = pc + 4 + imm * 4
            if op == 1 and rt in (16, 17, 18, 19):
                calls.add(target if valid(target) else f"0x{(base + target) & 0xFFFFFFFF:08X}")
            else:
                todo.append(target)
            todo.append(pc + 8)
        else:
            todo.append(pc + 4)
    def format_targets(values):
        return sorted(f"0x{x:08X}" if isinstance(x, int) else x for x in values)
    return {"instruction_count": len(seen), "truncated": truncated,
            "direct_calls": format_targets(calls), "jumps": format_targets(tails),
            "indirect": sorted(indirect)}


def analyze(capture, log):
    header, text = read_capture(capture)
    with log.open(encoding="utf-8", errors="replace") as stream:
        exports = matching_exports(stream, header)
    rows = []
    for offset, nids in sorted(exports.items()):
        rows.append({"offset": f"0x{offset:08X}", "nids": sorted(nids),
                     **walk(text, header["base"], offset)})
    return {"capture": {k: f"0x{v:08X}" for k, v in header.items()}, "exports": rows,
            "note": "Targets are text-relative offsets when internal. Jumps may be local or tail calls. "
                    "This is static analysis, not a record of executed calls."}


def write_listing(capture, destination, objdump):
    header, text = read_capture(capture)
    with tempfile.TemporaryDirectory() as directory:
        raw = Path(directory) / "browser.text"
        raw.write_bytes(text)
        result = subprocess.run(
            [objdump, "-D", "-b", "binary", "-m", "mips:allegrex",
             f"--adjust-vma=0x{header['base']:08X}", str(raw)],
            capture_output=True, check=True, text=True, errors="replace")
    destination.write_text(result.stdout, encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path, help="Local music_browser_text_*.bin file")
    parser.add_argument("log", type=Path, help="Matching music_browser_capture.log")
    parser.add_argument("--listing", type=Path, help="Write an Allegrex disassembly to this local file")
    parser.add_argument("--objdump", default="psp-objdump", help="PSPDEV objdump executable for --listing")
    args = parser.parse_args()
    try:
        report = analyze(args.capture, args.log)
        if args.listing:
            write_listing(args.capture, args.listing, args.objdump)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""End-to-end integration test:
1. Synthesizes a minimal decrypted MIPS ELF32 calling a helper function via `jal`
   and importing `IoFileMgrForUser::sceIoWrite` to print "Hello from AnyPSP!\\n".
2. Recompiles it to C++20 using `anypsp-recomp`.
3. Compiles the generated C++20 project linking against AnyPSP runtime & PRX libs.
4. Executes the native binary and verifies stdout and exit code 0.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def compute_nid(name: str) -> int:
    digest = hashlib.sha1(name.encode("ascii")).digest()
    return struct.unpack_from("<I", digest, 0)[0]


def asm_addiu(rt: int, rs: int, imm: int) -> int:
    return (0x09 << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)


def asm_lui(rt: int, imm: int) -> int:
    return (0x0F << 26) | (rt << 16) | (imm & 0xFFFF)


def asm_ori(rt: int, rs: int, imm: int) -> int:
    return (0x0D << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)


def asm_addu(rd: int, rs: int, rt: int) -> int:
    return (rs << 21) | (rt << 16) | (rd << 11) | 0x21


def asm_bne(rs: int, rt: int, offset_words: int) -> int:
    return (0x05 << 26) | (rs << 21) | (rt << 16) | (offset_words & 0xFFFF)


def asm_sw(rt: int, rs: int, imm: int) -> int:
    return (0x2B << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)


def asm_jal(addr: int) -> int:
    return (0x03 << 26) | ((addr >> 2) & 0x03FFFFFF)


def asm_jr(rs: int) -> int:
    return (rs << 21) | 0x08


def build_test_elf(out_path: Path) -> None:
    base = 0x08900000
    msg = b"Hello from AnyPSP!\n"

    # Memory layout within single PT_LOAD at file 0x100 -> vaddr 0x08900000 (size 0x200)
    # 0x000: SceModuleInfo (52 bytes)
    # 0x040: Import stub header (20 bytes)
    # 0x060: "IoFileMgrForUser\0"
    # 0x080: NID table [sceIoWrite]
    # 0x090: Import stub code (jr $ra; nop)
    # 0x0A0: Helper function add_loop (sums 1..4 = 10)
    # 0x0E0: Entry function (calls helper, stores result, calls sceIoWrite(1, msg, len), returns)
    # 0x160: message bytes
    seg = bytearray(0x200)

    # SceModuleInfo
    struct.pack_into("<HH", seg, 0x000, 0, 0x0101)
    seg[0x004:0x004 + 9] = b"E2ESample"
    struct.pack_into("<II", seg, 0x02C, base + 0x040, base + 0x054)

    # Import stub header
    struct.pack_into("<I", seg, 0x040, base + 0x060)
    seg[0x048] = 5  # ent_len in words
    struct.pack_into("<HII", seg, 0x04A, 1, base + 0x080, base + 0x090)

    lib_name = b"IoFileMgrForUser\x00"
    seg[0x060:0x060 + len(lib_name)] = lib_name
    struct.pack_into("<I", seg, 0x080, compute_nid("sceIoWrite"))
    struct.pack_into("<II", seg, 0x090, asm_jr(31), 0)

    # Helper function at 0x0A0:
    #   addiu $t0, $zero, 4
    #   addiu $v0, $zero, 0
    # loop:
    #   addu  $v0, $v0, $t0
    #   bne   $t0, $zero, loop (-2)
    #   addiu $t0, $t0, -1  (delay slot)
    #   jr    $ra
    #   nop
    helper_insns = [
        asm_addiu(8, 0, 4),
        asm_addiu(2, 0, 0),
        asm_addu(2, 2, 8),
        asm_bne(8, 0, -2),
        asm_addiu(8, 8, -1),
        asm_jr(31),
        0,
    ]
    for i, w in enumerate(helper_insns):
        struct.pack_into("<I", seg, 0x0A0 + i * 4, w)

    # Entry function at 0x0E0:
    #   addiu $sp, $sp, -16
    #   sw    $ra, 0($sp)
    #   jal   helper
    #   nop
    #   sw    $v0, 4($sp)
    #   addiu $a0, $zero, 1        (fd = stdout)
    #   lui   $a1, hi(msg_addr)
    #   ori   $a1, $a1, lo(msg_addr)
    #   addiu $a2, $zero, len(msg)
    #   jal   sceIoWrite_stub
    #   nop
    #   lw    $ra, 0($sp) -> skip, just restore stack and return (recompiled uses host stack)
    #   addiu $sp, $sp, 16
    #   jr    $ra
    #   nop
    msg_addr = base + 0x160
    entry_insns = [
        asm_addiu(29, 29, -16),
        asm_sw(31, 29, 0),
        asm_jal(base + 0x0A0),
        0,
        asm_sw(2, 29, 4),
        asm_addiu(4, 0, 1),
        asm_lui(5, (msg_addr >> 16) & 0xFFFF),
        asm_ori(5, 5, msg_addr & 0xFFFF),
        asm_addiu(6, 0, len(msg)),
        asm_jal(base + 0x090),
        0,
        asm_addiu(29, 29, 16),
        asm_jr(31),
        0,
    ]
    for i, w in enumerate(entry_insns):
        struct.pack_into("<I", seg, 0x0E0 + i * 4, w)

    seg[0x160:0x160 + len(msg)] = msg

    shstr = b"\x00.rodata.sceModuleInfo\x00.shstrtab\x00.text\x00"
    elf = bytearray(0x400)
    sections = 0x340
    # ELF header
    elf[0:4] = b"\x7fELF"
    elf[4] = 1  # ELFCLASS32
    elf[5] = 1  # ELFDATA2LSB
    elf[6] = 1  # EV_CURRENT
    struct.pack_into("<HHII", elf, 16, 2, 8, 1, base + 0x0E0)
    struct.pack_into("<II", elf, 28, 0x40, sections)
    struct.pack_into("<HHHHHH", elf, 40, 52, 32, 1, 40, 4, 2)

    # PT_LOAD phdr
    struct.pack_into("<IIIIIIII", elf, 0x40, 1, 0x100, base, base, len(seg), len(seg), 7, 16)

    # Shdr[1]: .rodata.sceModuleInfo
    struct.pack_into("<IIIIIIIIII", elf, sections + 40, 1, 1, 2, base, 0x100, 52, 0, 0, 4, 0)
    # Shdr[2]: .shstrtab
    struct.pack_into("<IIIIIIIIII", elf, sections + 80, 23, 3, 0, 0, 0x300, len(shstr), 0, 0, 1, 0)

    # Shdr[3]: .text, from the helper function on. Only its code is recompiled.
    struct.pack_into("<IIIIIIIIII", elf, sections + 120, 33, 1, 6, base + 0x0A0, 0x1A0, 0xC0, 0, 0, 4, 0)

    elf[0x100:0x100 + len(seg)] = seg
    elf[0x300:0x300 + len(shstr)] = shstr
    out_path.write_bytes(elf)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--recomp", required=True)
    parser.add_argument("--source-dir", required=True)
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--config", default="Release")
    args = parser.parse_args()

    tmp = Path(tempfile.mkdtemp(prefix="anypsp_e2e_"))
    try:
        elf_path = tmp / "synthetic.elf"
        gen_dir = tmp / "gen"
        build_dir = tmp / "build"
        build_test_elf(elf_path)

        subprocess.run(
            [args.recomp, str(elf_path), "--out", str(gen_dir), "--emit-report"],
            check=True,
        )

        # Write a tiny CMakeLists that builds against the already-built source tree
        # with tests disabled for speed.
        cmake_txt = f"""cmake_minimum_required(VERSION 3.22)
project(AnyPSPE2E LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(ANYPSP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("{Path(args.source_dir).as_posix()}" anypsp_core)
file(GLOB sources "${{CMAKE_CURRENT_SOURCE_DIR}}/*.cpp")
add_executable(recompiled_app ${{sources}})
target_include_directories(recompiled_app PRIVATE "${{CMAKE_CURRENT_SOURCE_DIR}}")
target_link_libraries(recompiled_app PRIVATE anypsp_prx anypsp_runtime anypsp_nid anypsp_gpu anypsp_mips)
"""
        (gen_dir / "CMakeLists.txt").write_text(cmake_txt, encoding="utf-8")

        subprocess.run(
            ["cmake", "-S", str(gen_dir), "-B", str(build_dir)],
            check=True,
        )
        subprocess.run(
            ["cmake", "--build", str(build_dir), "--config", args.config, "--target", "recompiled_app",
             "--parallel"],
            check=True,
        )

        candidates = [
            build_dir / args.config / "recompiled_app.exe",
            build_dir / args.config / "recompiled_app",
            build_dir / "recompiled_app.exe",
            build_dir / "recompiled_app",
        ]
        exe = next((p for p in candidates if p.exists()), None)
        if exe is None:
            print(f"Could not find compiled executable in {build_dir}", file=sys.stderr)
            return 1

        report = tmp / "run.json"
        res = subprocess.run([str(exe), "--report", str(report)], capture_output=True, text=True, check=True)
        print("E2E stdout:", repr(res.stdout))
        if "Hello from AnyPSP!" not in res.stdout:
            print("Expected 'Hello from AnyPSP!' in stdout!", file=sys.stderr)
            return 1
        interpreted = json.loads(report.read_text(encoding="utf-8"))["interpreted"]
        if interpreted:
            print(f"This was not recompiled: {interpreted}", file=sys.stderr)
            return 1
        return 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())

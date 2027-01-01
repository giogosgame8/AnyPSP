#!/usr/bin/env python3
"""End-to-end integration test:
1. Synthesizes a minimal decrypted MIPS ELF32 calling a helper function via `jal`
   and importing `IoFileMgrForUser::sceIoWrite` to print "Hello from AnyPSP!\\n".
2. Recompiles it to C++20 using `anypsp-recomp`.
3. Compiles the generated C++20 project linking against AnyPSP runtime & PRX libs.
4. Executes the native binary and verifies stdout and exit code 0.
5. Does the same with a program that draws, and compares points of the picture it shows.
6. Lets a program start another one in its place.
7. Recompiles code that a program copies over other code while it runs.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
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

    write_elf(out_path, seg, base, base + 0x0E0, 0x0A0, 0xC0)


def write_elf(out_path: Path, seg: bytearray, base: int, entry: int, text: int, text_size: int) -> None:
    """An ELF file with one segment, whose code starts at offset `text`."""
    shstr = b"\x00.rodata.sceModuleInfo\x00.shstrtab\x00.text\x00"
    names = 0x100 + len(seg)
    sections = names + 0x40
    elf = bytearray(sections + 4 * 40)
    # ELF header
    elf[0:4] = b"\x7fELF"
    elf[4] = 1  # ELFCLASS32
    elf[5] = 1  # ELFDATA2LSB
    elf[6] = 1  # EV_CURRENT
    struct.pack_into("<HHII", elf, 16, 2, 8, 1, entry)
    struct.pack_into("<II", elf, 28, 0x40, sections)
    struct.pack_into("<HHHHHH", elf, 40, 52, 32, 1, 40, 4, 2)

    # PT_LOAD phdr
    struct.pack_into("<IIIIIIII", elf, 0x40, 1, 0x100, base, base, len(seg), len(seg), 7, 16)

    # Shdr[1]: .rodata.sceModuleInfo
    struct.pack_into("<IIIIIIIIII", elf, sections + 40, 1, 1, 2, base, 0x100, 52, 0, 0, 4, 0)
    # Shdr[2]: .shstrtab
    struct.pack_into("<IIIIIIIIII", elf, sections + 80, 23, 3, 0, 0, names, len(shstr), 0, 0, 1, 0)
    # Shdr[3]: .text. Only its code is recompiled.
    struct.pack_into("<IIIIIIIIII", elf, sections + 120, 33, 1, 6, base + text, 0x100 + text, text_size, 0, 0, 4, 0)

    elf[0x100:0x100 + len(seg)] = seg
    elf[names:names + len(shstr)] = shstr
    out_path.write_bytes(elf)


WHITE, RED, GREEN, BLUE = 0xFFFFFFFF, 0xFF0000FF, 0xFF00FF00, 0xFFFF0000
BACKGROUND, PALE = 0xFF402010, 0x80FFFFFF
TRIANGLE = ((300, 140, RED), (400, 40, GREEN), (460, 240, BLUE))


def mix(*parts: tuple[float, int]) -> int:
    """The sum of colors, each times its share."""
    return sum(round(sum(share * (color >> shift & 0xFF) for share, color in parts)) << shift for shift in (0, 8, 16))


def triangle_color(x: int, y: int) -> int:
    """The color of a pixel of TRIANGLE: each corner counts as much as the area on its other side."""
    def area(a: tuple, b: tuple, c: tuple) -> float:
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])

    a, b, c = TRIANGLE
    middle = (x + 0.5, y + 0.5)
    parts = ((area(middle, b, c), a[2]), (area(a, middle, c), b[2]), (area(a, b, middle), c[2]))
    return mix(*((part / area(a, b, c), color) for part, color in parts))


# Points of the picture and their color (0xBBGGRR).
HALF = mix((128 / 255, PALE), (127 / 255, BACKGROUND))
PICTURE_POINTS = {
    (2, 2): BACKGROUND, (479, 271): BACKGROUND, (239, 100): BACKGROUND, (300, 60): BACKGROUND,
    (20, 20): RED, (99, 99): RED, (100, 100): BACKGROUND,                 # square
    (120, 20): HALF, (199, 99): HALF, (200, 100): BACKGROUND,             # half transparent square
    (221, 21): RED, (229, 21): GREEN, (221, 29): BLUE, (229, 29): WHITE,  # texture, 8 pixels per texel
    **{point: triangle_color(*point) for point in ((310, 135), (380, 62), (390, 130), (450, 225))},
}


def add_imports(seg: bytearray, base: int, name: bytes, libraries: dict[str, list[str]],
                stub_code: int = 0x100) -> dict[str, int]:
    """Writes the module information and the import stubs, all below 0x140 unless `stub_code` says where the stubs go.
    Returns the address of each stub."""
    stubs, names, nids = 0x040, 0x080, 0x0C0
    struct.pack_into("<HH", seg, 0, 0, 0x0101)
    seg[4:4 + len(name)] = name
    struct.pack_into("<II", seg, 0x02C, base + stubs, base + stubs + 20 * len(libraries))
    address: dict[str, int] = {}
    for library, functions in libraries.items():
        struct.pack_into("<IIBBHII", seg, stubs, base + names, 0, 5, 0, len(functions),
                         base + nids, base + stub_code)
        seg[names:names + len(library)] = library.encode("ascii")
        for function in functions:
            struct.pack_into("<I", seg, nids, compute_nid(function))
            struct.pack_into("<II", seg, stub_code, asm_jr(31), 0)
            address[function] = base + stub_code
            nids, stub_code = nids + 4, stub_code + 8
        stubs, names = stubs + 20, names + 0x20
    return address


def asm_call(function: int, *values: int) -> list[int]:
    words = []
    for register, value in enumerate(values, 4):
        words += [asm_lui(register, value >> 16), asm_ori(register, register, value & 0xFFFF)]
    return [*words, asm_jal(function), 0]


def build_starter_elf(out_path: Path) -> None:
    """A program that starts another one, next.elf in its own folder, in its place."""
    base, code, path = 0x08900000, 0x140, 0x1C0
    seg = bytearray(0x200)
    address = add_imports(seg, base, b"Starter", {"LoadExecForUser": ["sceKernelLoadExec"]})
    program = [*asm_call(address["sceKernelLoadExec"], base + path, 0), asm_jr(31), 0]
    struct.pack_into(f"<{len(program)}I", seg, code, *program)
    name = b"ms0:/PSP/GAME/HOMEBREW/next.elf"
    seg[path:path + len(name)] = name
    write_elf(out_path, seg, base, base + code, code, len(program) * 4)


def build_overlay_elf(out_path: Path) -> None:
    """A program that copies two functions to the same place, one after the other, and ends with 10 * first + second
    + what a function among its data returns."""
    base, code, data, place = 0x08900000, 0x140, 0x2C0, 0x08A00000
    seg = bytearray(0x340)
    address = add_imports(seg, base, b"Overlay", {
        "UtilsForUser": ["sceKernelIcacheInvalidateAll", "sceKernelLibcTime"],
        "LoadExecForUser": ["sceKernelExitGameWithStatus"],
    }, stub_code=0x318)  # behind the function among the data, which is saved together with them
    s0, s1, v0, t0, t1, t2, ra = 16, 17, 2, 8, 9, 10, 31

    def run_part(number: int) -> list[int]:
        part = []
        for at in range(0, 16, 4):  # copies four instructions
            part += [asm_lui(t0, base >> 16), 0x8D090000 | data + number * 16 + at,  # lw $t1, ..($t0)
                     asm_lui(t2, place >> 16), asm_sw(t1, t2, at)]
        return [*part, *asm_call(address["sceKernelIcacheInvalidateAll"]), asm_jal(place), 0]

    program = [
        asm_jal(base + data + 32), 0, asm_addu(s1, v0, 0),  # before any code is replaced
        *run_part(0), asm_addiu(t0, 0, 10), 0x00480018, 0x00008012,  # mult $v0, $t0; mflo $s0
        *run_part(1), asm_addu(4, s0, v0), asm_addu(4, 4, s1),
        asm_jal(address["sceKernelExitGameWithStatus"]), 0, asm_jr(ra), 0,
    ]
    assert code + len(program) * 4 <= data
    struct.pack_into(f"<{len(program)}I", seg, code, *program)
    # The first function returns 3. The second one jumps within itself and returns 4.
    struct.pack_into("<4I", seg, data, asm_jr(ra), asm_addiu(v0, 0, 3), 0, 0)
    struct.pack_into("<4I", seg, data + 16, asm_addiu(v0, 0, 4), asm_bne(v0, 0, 1), 0, asm_jr(ra))
    # The one among the data returns 5, or 4 when the PSP's function that it calls did nothing.
    struct.pack_into("<10I", seg, data + 32, asm_addiu(29, 29, -16), asm_sw(ra, 29, 12),
                     asm_addu(v0, 0, 0), asm_jal(address["sceKernelLibcTime"]), asm_addu(4, 0, 0),
                     0x8FBF000C, 0x0002102B, asm_addiu(v0, v0, 4),  # lw $ra, 12($sp); sltu $v0, $zero, $v0
                     asm_jr(ra), asm_addiu(29, 29, 16))
    write_elf(out_path, seg, base, base + code, code, len(program) * 4)


def build_picture_elf(out_path: Path) -> None:
    """A program that draws one picture with the GE and shows it for good."""
    base = 0x08900000
    code, ge_list, vertices, texture = 0x140, 0x200, 0x300, 0x500
    seg = bytearray(0x600)
    address = add_imports(seg, base, b"Picture", {
        "sceGe_user": ["sceGeListEnQueue", "sceGeDrawSync"],
        "sceDisplay": ["sceDisplaySetMode", "sceDisplaySetFrameBuf", "sceDisplayWaitVblankStart"],
    })

    def call(function: str, *values: int) -> list[int]:
        return asm_call(address[function], *values)

    program = [
        *call("sceGeListEnQueue", base + ge_list, 0, 0xFFFFFFFF, 0),
        *call("sceGeDrawSync", 0),
        *call("sceDisplaySetMode", 0, 480, 272),
        *call("sceDisplaySetFrameBuf", 0x04000000, 512, 3, 1),
        *call("sceDisplayWaitVblankStart"),
        asm_bne(29, 0, -3), 0,  # again and again
        asm_jr(31), 0,
    ]
    struct.pack_into(f"<{len(program)}I", seg, code, *program)

    commands = [
        0x9C000000, 0x9D040200, 0xD2000003,            # picture at the start of video memory, 512 wide, 8888
        0xD4000000, 0xD5000000 | 271 << 10 | 479,      # draw everywhere on the screen
        0x50000001, 0x10080000,                        # blend colors between corners, base address
    ]
    data = bytearray()

    def draw(shape: int, *corners: tuple[int, int, int]) -> None:
        commands.extend([0x12800000 | 2 << 7 | 7 << 2, 0x01000000 | (base + vertices + len(data)) & 0xFFFFFF,
                         0x04000000 | shape << 16 | len(corners)])
        for x, y, color in corners:
            data.extend(struct.pack("<I4H", color, x, y, 0, 0))

    triangles, sprites = 3, 6
    draw(sprites, (0, 0, BACKGROUND), (480, 272, BACKGROUND))
    draw(sprites, (20, 20, RED), (100, 100, RED))
    commands += [0x21000001, 0xDF000032]               # blend: source alpha, 1 - source alpha
    draw(sprites, (120, 20, PALE), (200, 100, PALE))
    commands += [0x21000000]
    draw(triangles, *TRIANGLE)
    texture_address = base + texture
    commands += [
        0x1E000001, 0xC2000000, 0xC3000003,            # texture, not swizzled, 8888
        0xA0000000 | texture_address & 0xFFFFFF, 0xA8000000 | texture_address >> 24 << 16 | 4,
        0xB8000101, 0xC6000000, 0xC9000003, 0xCB000000,  # 2x2, nearest, replaces the color
        0x12800000 | 2 << 7 | 2, 0x01000000 | (base + vertices + len(data)) & 0xFFFFFF,
        0x04000000 | sprites << 16 | 2,
    ]
    data += struct.pack("<5H", 0, 0, 220, 20, 0) + struct.pack("<5H", 2, 2, 236, 36, 0)
    commands += [0x0F000000, 0x0C000000]
    assert ge_list + len(commands) * 4 <= vertices and vertices + len(data) <= texture
    struct.pack_into(f"<{len(commands)}I", seg, ge_list, *commands)
    seg[vertices:vertices + len(data)] = data
    struct.pack_into("<8I", seg, texture, RED, GREEN, 0, 0, BLUE, WHITE, 0, 0)

    write_elf(out_path, seg, base, base + code, code, len(program) * 4)


def check_picture(path: Path) -> list[str]:
    """Compares a saved picture with PICTURE_POINTS. Blended colors may be off by 2."""
    data = path.read_bytes()
    width, height = struct.unpack_from("<ii", data, 18)
    if (width, height) != (480, 272):
        return [f"the picture has {width}x{height} pixels"]
    wrong = []
    for (x, y), expected in PICTURE_POINTS.items():
        blue, green, red = data[54 + ((height - 1 - y) * width + x) * 4:][:3]
        want = (expected & 0xFF, expected >> 8 & 0xFF, expected >> 16 & 0xFF)
        if any(abs(a - b) > 2 for a, b in zip((red, green, blue), want)):
            wrong.append(f"({x}, {y}) is {(red, green, blue)} instead of {want}")
    return wrong


def describe_threads(pid: int) -> str:
    """Where the threads of a program are that does not end, in one line. Empty without a debugger."""
    if not shutil.which("gdb"):
        return ""
    command = ["gdb", "-p", str(pid), "-batch", "-ex", "thread apply all bt 8"]
    if os.environ.get("CI") and shutil.which("sudo"):
        command = ["sudo", "-n", *command]
    try:
        text = subprocess.run(command, capture_output=True, text=True, timeout=60).stdout
    except (OSError, subprocess.TimeoutExpired):
        return ""
    names = re.findall(r"^(Thread \d+)|^#\d+ +(?:0x[0-9a-f]+ in )?([^ (]+)", text, re.MULTILINE)
    return " ".join(f"| {thread}:" if thread else function for thread, function in names)


def run_program(command: list[str], **options) -> subprocess.CompletedProcess:
    """Like subprocess.run, and tells which program did not end, and where it was."""
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, **options) as process:
        try:
            stdout, stderr = process.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            where = describe_threads(process.pid)
            process.kill()
            stdout, stderr = process.communicate()
            raise SystemExit(f"Error: {Path(command[0]).name} {command[1:]} did not end. {where}\n{stdout}{stderr}")
    return subprocess.CompletedProcess(command, process.returncode, stdout, stderr)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--recomp", required=True)
    parser.add_argument("--source-dir", required=True)
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--config", default="Release")
    parser.add_argument("--compiler", type=Path, help="build with this folder of the download instead of CMake")
    parser.add_argument("--keep-picture", type=Path, help="copy the picture to this BMP file")
    args = parser.parse_args()

    tmp = Path(tempfile.mkdtemp(prefix="anypsp_e2e_"))
    try:
        programs = {"hello": build_test_elf, "picture": build_picture_elf, "starter": build_starter_elf,
                    "overlay": build_overlay_elf}
        build_dir = tmp / "build"
        # Write a tiny CMakeLists that builds against the source tree with tests disabled for speed.
        cmake_txt = f"""cmake_minimum_required(VERSION 3.22)
project(AnyPSPE2E LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(ANYPSP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("{Path(args.source_dir).as_posix()}" anypsp_core)
"""
        for name, build_elf in programs.items():
            build_elf(tmp / f"{name}.elf")
            subprocess.run([args.recomp, str(tmp / f"{name}.elf"), "--out", str(tmp / name), "--emit-report"],
                           check=True)
            cmake_txt += f"""file(GLOB sources "${{CMAKE_CURRENT_SOURCE_DIR}}/{name}/*.cpp")
add_executable({name} ${{sources}})
target_include_directories({name} PRIVATE "${{CMAKE_CURRENT_SOURCE_DIR}}/{name}")
target_link_libraries({name} PRIVATE anypsp_prx anypsp_runtime anypsp_nid anypsp_gpu anypsp_mips)
"""
        (tmp / "CMakeLists.txt").write_text(cmake_txt, encoding="utf-8")

        def build(*names: str) -> None:
            if not args.compiler:
                subprocess.run(["cmake", "-S", str(tmp), "-B", str(build_dir)], check=True)
                subprocess.run(["cmake", "--build", str(build_dir), "--config", args.config, "--target", *names,
                                "--parallel"], check=True)
                return
            build_dir.mkdir(exist_ok=True)
            parts = args.compiler.resolve() / "anypsp"
            for name in names:
                # Without the user's PATH, so that nothing else is needed.
                subprocess.run([str(args.compiler.resolve() / "bin" / "clang-23.exe"), f"@{parts / 'options.txt'}", "-I",
                                str(parts / "include"), *map(str, (tmp / name).glob("*.cpp")), "-o",
                                str(build_dir / f"{name}.exe"), "-L", str(parts / "lib"), f"@{parts / 'libraries.txt'}"],
                               check=True, env={key: os.environ[key] for key in ("SystemRoot", "TEMP", "TMP")})

        build(*programs)

        def find(name: str) -> Path:
            places = [build_dir / args.config, build_dir]
            return next(p for d in places for p in (d / f"{name}.exe", d / name) if p.is_file())

        def run(name: str, *options: str, **variables: str) -> str:
            result = run_program([str(find(name)), *options], cwd=tmp, env=dict(os.environ, **variables))
            if result.returncode != 0:
                raise SystemExit(f"Error: {name} ended with {result.returncode}: {result.stdout}{result.stderr}")
            return result.stdout + result.stderr

        errors = []
        output = run("hello", "--report", str(tmp / "hello.json"))
        print("E2E stdout:", repr(output))
        if "Hello from AnyPSP!" not in output:
            errors.append("Expected 'Hello from AnyPSP!' in stdout!")
        run("picture", "--report", str(tmp / "picture.json"), "--max-vblanks", "5")
        for name in ("hello", "picture"):
            interpreted = json.loads((tmp / f"{name}.json").read_text(encoding="utf-8"))["interpreted"]
            if interpreted:
                errors.append(f"This was not recompiled in {name}: {interpreted}")
        run("picture", ANYPSP_SAVE_FRAME="0:early.bmp")  # over before anybody looks, as on a busy computer
        for _ in range(20):  # starting and ending must work every time
            run("picture", ANYPSP_SAVE_FRAME="5:picture.bmp")
        if args.keep_picture:
            shutil.copyfile(tmp / "picture.bmp", args.keep_picture)
        errors += [f"Picture: {error}" for error in check_picture(tmp / "picture.bmp")]

        # A program starts another one: from its file, then the recompiled version of it.
        folder = tmp / "anypsp_root" / "ms0" / "PSP" / "GAME" / "HOMEBREW"
        folder.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(tmp / "hello.elf", folder / "next.elf")
        output = run("starter")
        wanted = re.search(r"programs/[0-9A-F]{16}(\.exe)?", output)
        if "Hello from AnyPSP!" not in output or not wanted:
            errors.append(f"The second program did not run in the interpreter: {output!r}")
        else:
            recompiled = find("starter").parent / wanted.group()
            recompiled.parent.mkdir()
            shutil.copy(find("hello"), recompiled)
            output = run("starter")
            if "Hello from AnyPSP!" not in output or "interpreter" in output:
                errors.append(f"The recompiled second program did not run: {output!r}")
        # A program replaces its code: first in the interpreter, then with native code for both parts.
        for step in ("first", "second"):
            result = run_program([str(find("overlay")), "--keep-modules", str(tmp / "kept"), "--report",
                                  str(tmp / "overlay.json")], cwd=tmp)
            interpreted = json.loads((tmp / "overlay.json").read_text(encoding="utf-8"))["interpreted"]
            if result.returncode != 39 or bool(interpreted) != (step == "first"):
                errors.append(f"Overlays, {step} run: result {result.returncode}, interpreted {interpreted}: {result.stderr[-300:]}")
            if step == "first":
                subprocess.run([args.recomp, str(tmp / "overlay.elf"), "--out", str(tmp / "overlay"), "--modules",
                                str(tmp / "kept")], check=True)
                build("overlay")
        for error in errors:
            print(f"Error: {error}", file=sys.stderr)
        return 1 if errors else 0
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())

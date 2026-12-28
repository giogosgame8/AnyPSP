#!/usr/bin/env python3
"""Speed of recompiled code: small programs that only compute.

    python tests/bench/cpu_bench.py <output folder>

writes one PSP program per kind of work (<name>.elf). Recompile and build them like any other
program, then compare how long they take. Each one ends with eight hexadecimal digits that
depend on everything it computed, so a faster version can be checked against a slower one.
"""

from __future__ import annotations

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "integration"))
from run_e2e import compute_nid  # noqa: E402

BASE = 0x08900000
WRITE_STUB, CODE = BASE + 0x90, BASE + 0x200
DATA = 0x08A00000  # 1 MB further, not part of the file

ZERO, V0, V1, A0, A1, A2, A3 = 0, 2, 3, 4, 5, 6, 7
T0, T1, T2, T3, T4, T5, T6 = range(8, 15)
S0, S1, SP, RA = 16, 17, 29, 31


class Assembler:
    def __init__(self) -> None:
        self.words: list[int] = []
        self.labels: dict[str, int] = {}
        self.branches: list[tuple[int, str]] = []

    def label(self, name: str) -> None:
        self.labels[name] = len(self.words)

    def raw(self, word: int) -> None:
        self.words.append(word)

    def r(self, funct: int, rd: int, rs: int, rt: int, sa: int = 0) -> None:
        self.raw(rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct)

    def i(self, op: int, rt: int, rs: int, imm: int) -> None:
        self.raw(op << 26 | rs << 21 | rt << 16 | (imm & 0xFFFF))

    def addu(self, rd: int, rs: int, rt: int) -> None: self.r(0x21, rd, rs, rt)
    def xor(self, rd: int, rs: int, rt: int) -> None: self.r(0x26, rd, rs, rt)
    def sltu(self, rd: int, rs: int, rt: int) -> None: self.r(0x2B, rd, rs, rt)
    def sll(self, rd: int, rt: int, sa: int) -> None: self.r(0x00, rd, 0, rt, sa)
    def srl(self, rd: int, rt: int, sa: int) -> None: self.r(0x02, rd, 0, rt, sa)
    def addiu(self, rt: int, rs: int, imm: int) -> None: self.i(0x09, rt, rs, imm)
    def lw(self, rt: int, rs: int, imm: int) -> None: self.i(0x23, rt, rs, imm)
    def sw(self, rt: int, rs: int, imm: int) -> None: self.i(0x2B, rt, rs, imm)
    def lwc1(self, ft: int, rs: int, imm: int) -> None: self.i(0x31, ft, rs, imm)
    def swc1(self, ft: int, rs: int, imm: int) -> None: self.i(0x39, ft, rs, imm)
    def fpu(self, funct: int, fd: int, fs: int, ft: int) -> None:
        self.raw(0x46000000 | ft << 16 | fs << 11 | fd << 6 | funct)

    def li(self, rt: int, value: int) -> None:
        self.i(0x0F, rt, 0, value >> 16)
        self.i(0x0D, rt, rt, value & 0xFFFF)

    def branch(self, op: int, rs: int, rt: int, target: str) -> None:
        self.branches.append((len(self.words), target))
        self.i(op, rt, rs, 0)

    def bne(self, rs: int, rt: int, target: str) -> None: self.branch(0x05, rs, rt, target)
    def beq(self, rs: int, rt: int, target: str) -> None: self.branch(0x04, rs, rt, target)

    def jal(self, target: str) -> None:
        self.branches.append((len(self.words), target))
        self.raw(0x03 << 26)

    def nop(self) -> None: self.raw(0)

    def ret(self) -> None:
        self.r(0x08, 0, RA, 0)
        self.nop()

    def code(self) -> bytes:
        for at, target in self.branches:
            to = self.labels[target]
            if self.words[at] >> 26 == 0x03:
                self.words[at] |= (CODE + to * 4) >> 2 & 0x03FFFFFF
            else:
                self.words[at] |= (to - at - 1) & 0xFFFF
        return struct.pack(f"<{len(self.words)}I", *self.words)


def integers(a: Assembler) -> None:
    """A random number generator: only registers."""
    a.li(V0, 0x12345678)
    a.li(T0, 40_000_000)
    a.label("loop")
    a.sll(T1, V0, 13)
    a.xor(V0, V0, T1)
    a.srl(T1, V0, 17)
    a.xor(V0, V0, T1)
    a.sll(T1, V0, 5)
    a.addiu(T0, T0, -1)
    a.bne(T0, ZERO, "loop")
    a.xor(V0, V0, T1)


def memory(a: Assembler) -> None:
    """Passes over 64 KB that change every word."""
    a.li(T0, 2000)
    a.li(V0, 1)
    a.label("pass")
    a.li(T1, DATA)
    a.li(T2, DATA + 0x10000)
    a.label("word")
    a.lw(T3, T1, 0)
    a.lw(T4, T1, 4)
    a.addu(V0, V0, T3)
    a.xor(T4, T4, V0)
    a.sw(V0, T1, 0)
    a.addiu(T1, T1, 8)
    a.bne(T1, T2, "word")
    a.sw(T4, T1, -4)
    a.addiu(T0, T0, -1)
    a.bne(T0, ZERO, "pass")
    a.nop()


def calls(a: Assembler) -> None:
    """Fibonacci numbers by recursion."""
    a.addiu(A0, ZERO, 34)
    a.jal("fib")
    a.nop()
    a.beq(ZERO, ZERO, "end")
    a.nop()
    a.label("fib")
    a.i(0x0B, T0, A0, 2)  # sltiu
    a.beq(T0, ZERO, "more")
    a.nop()
    a.addu(V0, A0, ZERO)
    a.ret()
    a.label("more")
    a.addiu(SP, SP, -16)
    a.sw(RA, SP, 12)
    a.sw(S0, SP, 8)
    a.sw(S1, SP, 4)
    a.addu(S0, A0, ZERO)
    a.jal("fib")
    a.addiu(A0, A0, -1)
    a.addu(S1, V0, ZERO)
    a.jal("fib")
    a.addiu(A0, S0, -2)
    a.addu(V0, V0, S1)
    a.lw(RA, SP, 12)
    a.lw(S0, SP, 8)
    a.lw(S1, SP, 4)
    a.r(0x08, 0, RA, 0)
    a.addiu(SP, SP, 16)
    a.label("end")


def fill(a: Assembler) -> None:
    """Writes 1024 floats between 1 and 2 to DATA."""
    a.li(T1, DATA)
    a.li(T3, 0x3F800000)
    a.li(T4, 0x00001FFF)
    a.addiu(T2, ZERO, 1024)
    a.label("fill")
    a.sw(T3, T1, 0)
    a.addu(T3, T3, T4)
    a.addiu(T2, T2, -1)
    a.bne(T2, ZERO, "fill")
    a.addiu(T1, T1, 4)


def floats(a: Assembler) -> None:
    """Smooths a list of floats again and again."""
    fill(a)
    a.li(T0, 20_000)
    a.li(T3, 0x3F000000)
    a.raw(0x44800000 | T3 << 16 | 4 << 11)  # mtc1 t3, f4 = 0.5
    a.label("pass")
    a.li(T1, DATA)
    a.li(T2, DATA + 1020 * 4)
    a.label("next")
    a.lwc1(0, T1, 0)
    a.lwc1(1, T1, 4)
    a.fpu(0x00, 2, 0, 1)
    a.fpu(0x02, 2, 2, 4)
    a.addiu(T1, T1, 4)
    a.bne(T1, T2, "next")
    a.swc1(2, T1, -4)
    a.addiu(T0, T0, -1)
    a.bne(T0, ZERO, "pass")
    a.nop()
    a.lw(V0, T1, -512)


def vectors(a: Assembler) -> None:
    """Transforms vectors with a matrix, as games do with positions."""
    fill(a)
    a.li(T3, 0x3E800000)
    a.raw(0x48E00000 | T3 << 16 | 0x20)  # mtv t3, S001
    a.li(T1, DATA)
    for column in range(4):
        a.raw(0xD8000000 | T1 << 21 | column << 16 | column * 16)  # lv.q C0c0
    a.li(T0, 20_000)
    a.label("pass")
    a.li(T1, DATA + 64)
    a.li(T2, DATA + 64 + 64 * 16)
    a.label("next")
    a.raw(0xD8000000 | T1 << 21 | 4 << 16)            # lv.q C100, 0(t1)
    a.raw(0xF1800000 | 4 << 16 | 0x8080 | 0x20 << 8 | 5)  # vtfm4.q C110, E000, C100
    a.raw(0x64800000 | 5 << 16 | 0x8080 | 5 << 8 | 6)  # vdot.q S120, C110, C110
    a.raw(0xD0110000 | 6 << 8 | 7)                    # vrsq.s S130, S120
    a.raw(0x65000000 | 7 << 16 | 0x8080 | 5 << 8 | 5)  # vscl.q C110, C110, S130
    a.raw(0x60000000 | 5 << 16 | 0x8080 | 4 << 8 | 4)  # vadd.q C100, C100, C110
    a.raw(0x64000000 | 4 << 16 | 0x8080 | 5 << 8 | 4)  # vmul.q C100, C110, C100
    a.addiu(T1, T1, 16)
    a.bne(T1, T2, "next")
    a.raw(0xF8000000 | T1 << 21 | 4 << 16 | (-16 & 0xFFFC))  # sv.q C100, -16(t1)
    a.addiu(T0, T0, -1)
    a.bne(T0, ZERO, "pass")
    a.nop()
    a.lw(V0, T1, -64)


KERNELS = [integers, memory, calls, floats, vectors]


def program(kernel) -> bytes:
    a = Assembler()
    a.addiu(SP, SP, -32)
    a.sw(RA, SP, 28)
    kernel(a)
    # Prints $v0 as hexadecimal digits.
    a.addiu(T1, SP, 8)
    a.addiu(T2, SP, 16)
    a.label("digit")
    a.srl(T3, V0, 28)
    a.sll(V0, V0, 4)
    a.i(0x0B, T4, T3, 10)  # sltiu
    a.bne(T4, ZERO, "store")
    a.addiu(T5, T3, 0x30)
    a.addiu(T5, T3, 0x57)
    a.label("store")
    a.i(0x28, T5, T1, 0)  # sb
    a.addiu(T1, T1, 1)
    a.bne(T1, T2, "digit")
    a.nop()
    a.addiu(A0, ZERO, 1)
    a.addiu(A1, SP, 8)
    a.raw(0x03 << 26 | WRITE_STUB >> 2 & 0x03FFFFFF)
    a.addiu(A2, ZERO, 8)
    a.lw(RA, SP, 28)
    a.addiu(SP, SP, 32)
    a.addu(V0, ZERO, ZERO)
    a.ret()
    code = a.code()

    segment = bytearray(CODE - BASE)
    struct.pack_into("<HH", segment, 0, 0, 0x0101)
    segment[4:12] = b"CpuBench"
    struct.pack_into("<II", segment, 0x2C, BASE + 0x40, BASE + 0x54)
    struct.pack_into("<I", segment, 0x40, BASE + 0x60)
    segment[0x48] = 5
    struct.pack_into("<HII", segment, 0x4A, 1, BASE + 0x80, WRITE_STUB)
    segment[0x60:0x71] = b"IoFileMgrForUser\0"
    struct.pack_into("<III", segment, 0x80, compute_nid("sceIoWrite"), 0, 0)
    struct.pack_into("<II", segment, 0x90, 0x03E00008, 0)
    segment += code
    # The program header is followed by sections that mark the module information and the code.
    names = b"\0.rodata.sceModuleInfo\0.shstrtab\0.text\0"
    names_at = 0x100 + len(segment)
    sections_at = (names_at + len(names) + 3) & ~3
    header = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01" + bytes(9), 2, 8, 1, CODE, 52, sections_at, 0,
                         52, 32, 1, 40, 4, 2)
    header += struct.pack("<8I", 1, 0x100, BASE, BASE, len(segment), len(segment), 7, 16)
    sections = bytes(40)
    sections += struct.pack("<10I", 1, 1, 2, BASE, 0x100, 52, 0, 0, 4, 0)
    sections += struct.pack("<10I", 23, 3, 0, 0, names_at, len(names), 0, 0, 1, 0)
    sections += struct.pack("<10I", 33, 1, 6, CODE, 0x100 + CODE - BASE, len(code), 0, 0, 4, 0)
    return (header.ljust(0x100, b"\0") + segment + names).ljust(sections_at, b"\0") + sections


def main() -> int:
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for kernel in KERNELS:
        (out / f"{kernel.__name__}.elf").write_bytes(program(kernel))
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Puts the download for Windows together: the launcher, the recompiler, and a compiler for games.

AnyPSP has to be built with llvm-mingw (https://github.com/mstorsjo/llvm-mingw) before, because the download contains
the finished libraries of that build, and the same compiler builds the games with them.

    cmake -S . -B build-mingw -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release ...
    cmake --build build-mingw --parallel
    python tools/pack_release.py --build build-mingw --llvm-mingw <folder> --version 0.1.0-beta.1 --out AnyPSP.zip
"""
from __future__ import annotations

import argparse
import re
import shutil
import zipfile
from pathlib import Path

SOURCE = Path(__file__).resolve().parent.parent
TARGET = "x86_64-w64-mingw32"
# Everything that libraries of AnyPSP need comes after them.
LIBRARIES = ["prx", "runtime", "nid", "gpu", "mips", "loader", "at3", "media", "ffmpeg", "zlib_inflate"]
WINDOWS_LIBRARIES = ["d3d11", "d3dcompiler", "ole32", "windowscodecs", "ws2_32", "iphlpapi", "secur32", "winmm", "bcrypt",
                     "user32", "gdi32", "shell32", "uuid"]
OPTIONS = [f"--target={TARGET}", "-rtlib=compiler-rt", "-unwindlib=libunwind", "-stdlib=libc++", "-fuse-ld=lld", "-static",
           "-std=c++20", "-O2", "-DNDEBUG", "-w", "-Wno-unused-command-line-argument"]
COMPILER = ["clang-23.exe", "ld.lld.exe", "libLLVM-23.dll", "libclang-cpp.dll", "libc++.dll", "libunwind.dll",
            "libwinpthread-1.dll"]
LICENSES = {"AnyPSP.txt": "LICENSE", "at3_standalone.txt": "third_party/at3_standalone/LICENSE",
            "ffmpeg.txt": "third_party/ffmpeg/COPYING.LGPLv2.1", "ffmpeg-notes.md": "third_party/ffmpeg/LICENSE.md",
            "ffmpeg-credits.txt": "third_party/ffmpeg/CREDITS", "minimp3.txt": "third_party/minimp3/LICENSE",
            "sfmt.txt": "third_party/sfmt/LICENSE.txt", "zlib.txt": "third_party/zlib/LICENSE"}


def copy(source: Path, target: Path) -> None:
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, target)


def copy_folder(source: Path, target: Path, *suffixes: str) -> None:
    for path in source.rglob("*"):
        if path.is_file() and (not suffixes or path.suffix in suffixes):
            copy(path, target / path.relative_to(source))


def pack(build: Path, llvm: Path, version: str, folder: Path) -> None:
    for name in ("anypsp-launcher.exe", "anypsp-recomp.exe"):
        copy(build / name, folder / name)
    (folder / "READ ME FIRST.txt").write_text((SOURCE / "docs/user/DOWNLOAD.txt").read_text(encoding="utf-8")
                                              .replace("@VERSION@", version), encoding="utf-8", newline="\r\n")
    for name, path in LICENSES.items():
        copy(SOURCE / path, folder / "licenses" / name)
    copy(llvm / "LICENSE.TXT", folder / "licenses" / "llvm.txt")
    for path in (llvm / TARGET / "share" / "mingw32").glob("COPYING*"):
        copy(path, folder / "licenses" / f"mingw-w64-{path.name.removesuffix('.txt')}.txt")

    compiler = folder / "compiler"
    for name in COMPILER:
        copy(llvm / "bin" / name, compiler / "bin" / name)
    copy_folder(llvm / "include", compiler / "include", "", ".h", ".inl", ".inc", ".modulemap")
    copy_folder(llvm / TARGET / "lib", compiler / TARGET / "lib")
    copy_folder(llvm / "lib" / "clang" / "23" / "include", compiler / "lib" / "clang" / "23" / "include")
    runtime = Path("lib/clang/23/lib/windows/libclang_rt.builtins-x86_64.a")
    copy(llvm / runtime, compiler / runtime)

    parts = compiler / "anypsp"
    copy_folder(SOURCE / "core", parts / "include", ".hpp")
    for name in LIBRARIES:
        copy(next(build.rglob(f"libanypsp_{name}.a")), parts / "lib" / f"libanypsp_{name}.a")
    (parts / "options.txt").write_text("\n".join(OPTIONS) + "\n")
    (parts / "libraries.txt").write_text("\n".join(
        ["-Wl,--start-group", *(f"-lanypsp_{name}" for name in LIBRARIES), "-Wl,--end-group",
         *(f"-l{name}" for name in WINDOWS_LIBRARIES), "-lc++"]) + "\n")
    (parts / "version.txt").write_text(version + "\n")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--build", type=Path, required=True, help="AnyPSP, built with llvm-mingw")
    parser.add_argument("--llvm-mingw", type=Path, required=True)
    parser.add_argument("--version", required=True, help="small letters, digits, dots and hyphens")
    parser.add_argument("--folder", type=Path, required=True, help="new folder for the files")
    parser.add_argument("--out", type=Path, help="also pack the folder into this ZIP file")
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9a-z.-]+", args.version):
        parser.error("the version has other characters than small letters, digits, dots and hyphens")
    if args.folder.exists():
        parser.error(f"{args.folder} is already there")
    pack(args.build, args.llvm_mingw, args.version, args.folder)
    files = sorted(path for path in args.folder.rglob("*") if path.is_file())
    print(f"{len(files)} files, {sum(path.stat().st_size for path in files) / 2**20:.0f} MB")
    if args.out:
        with zipfile.ZipFile(args.out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as out:
            for path in files:
                out.write(path, Path("AnyPSP") / path.relative_to(args.folder))
        print(f"{args.out}: {args.out.stat().st_size / 2**20:.0f} MB")


if __name__ == "__main__":
    main()

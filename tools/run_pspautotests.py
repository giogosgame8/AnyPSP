#!/usr/bin/env python3
"""Run the pspautotests suite through the recompiler and compare with real hardware.

pspautotests (https://github.com/hrydgard/pspautotests) contains small PSP programs and
the output they produced on a real PSP. The suite is not part of this repository: this
script downloads a pinned revision into ``--suite`` when that folder does not exist.

    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel
    python3 tools/run_pspautotests.py --build build cpu/ threads/mutex

Each test is recompiled, compiled with the host C++ compiler and run in an empty folder.
Statuses: PASS, FAIL (different output), CRASH, TIMEOUT, NOOUT (nothing printed),
RECOMP and COMPILE (the program could not be built).
"""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import difflib
import functools
import hashlib
import itertools
import json
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

SUITE_URL = "https://github.com/hrydgard/pspautotests.git"
SUITE_COMMIT = "59f23c0"
NETWORKS = itertools.count()  # every test gets one of its own
CACHE_LIMIT = 6 << 30  # bytes of object files; all tests together need about 4 GB
# Compilers must not make the computer unusable. Tests themselves run at normal priority.
LOW_PRIORITY = getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0)
REPO = Path(__file__).resolve().parent.parent


def fetch_suite(folder: Path) -> None:
    print(f"Downloading pspautotests {SUITE_COMMIT} into {folder}")
    subprocess.run(["git", "clone", "--quiet", SUITE_URL, str(folder)], check=True)
    subprocess.run(["git", "-C", str(folder), "checkout", "--quiet", SUITE_COMMIT], check=True)


def find_tests(suite: Path, filters: list[str]) -> list[str]:
    root = suite / "tests"
    names = []
    for prx in sorted(root.rglob("*.prx")):
        name = prx.relative_to(root).with_suffix("").as_posix()
        if prx.with_suffix(".expected").exists() and (
            not filters or any(name.startswith(f) for f in filters)
        ):
            names.append(name)
    return names


def find_one(build: Path, pattern: str) -> Path:
    matches = sorted(p for p in build.rglob(pattern) if p.is_file())
    if not matches:
        sys.exit(f"{pattern} not found in {build}: build the project first")
    return matches[0]


def lines(data: bytes) -> list[str]:
    return data.decode("latin-1").replace("\r\n", "\n").rstrip("\n").split("\n")


def msvc_environment() -> dict[str, str]:
    """The environment of the newest Visual Studio with C++ tools."""
    if shutil.which("cl"):
        return dict(os.environ)
    installer = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio" / "Installer"
    found = subprocess.run(
        [str(installer / "vswhere.exe"), "-latest", "-products", "*", "-property", "installationPath",
         "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64"],
        capture_output=True, text=True, check=True).stdout.strip()
    if not found:
        sys.exit("No Visual Studio C++ tools found")
    script = Path(found) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
    env = dict(os.environ, PATH=f"{installer}{os.pathsep}{os.environ['PATH']}")
    dump = subprocess.run(f'call "{script}" >nul && set', shell=True, env=env,
                          capture_output=True, text=True, check=True).stdout
    return dict(line.split("=", 1) for line in dump.splitlines() if "=" in line)


def compile_flags(args: argparse.Namespace) -> list[str]:
    if args.msvc:
        return [args.cl, "/nologo", "/std:c++20", "/permissive-", "/utf-8", "/EHsc", "/MD", "/Od",
                "/bigobj", "/DNOMINMAX", f"/I{REPO / 'core'}"]
    return [args.cxx, "-std=c++20", args.opt, f"-I{REPO / 'core'}"]


def compiler_digest(args: argparse.Namespace) -> bytes:
    """Hash of the compiler and its options."""
    digest = hashlib.sha256("\0".join(compile_flags(args)).encode())
    version = subprocess.run([compile_flags(args)[0]] + ([] if args.msvc else ["--version"]),
                             capture_output=True, env=args.env)
    digest.update(version.stdout + version.stderr)
    return digest.digest()


@functools.lru_cache(maxsize=None)
def included_headers(path: Path) -> frozenset[Path]:
    """The project headers a file includes, directly or through other headers."""
    found: set[Path] = set()
    todo = [path]
    while todo:
        text = todo.pop().read_text(encoding="utf-8")
        for name in re.findall(r'^\s*#\s*include\s+"([^"]+)"', text, re.MULTILINE):
            header = REPO / "core" / name
            if header.exists() and header not in found:
                found.add(header)
                todo.append(header)
    return frozenset(found)


def disc_record(name: bytes, sector: int, size: int, folder: bool) -> bytes:
    both = lambda value, width: value.to_bytes(width, "little") + value.to_bytes(width, "big")
    record = (b"\0" + both(sector, 4) + both(size, 4) + bytes([108, 1, 1, 0, 0, 0, 0, 2 if folder else 0, 0, 0])
              + both(1, 2) + bytes([len(name)]) + name)
    record += b"\0" * (1 - len(record) % 2)
    return bytes([len(record) + 1]) + record


def make_disc(suite: Path) -> bytes:
    """A small ISO 9660 image laid out like the disc of the recorded results.

    The suite's own image is a different one. All files are empty except PARAM.SFO, whose
    contents are in the source of the test that reads it.
    """
    source = (suite / "tests" / "umd" / "raw_access" / "raw_access.c").read_text(encoding="latin-1")
    table = source[source.index("dataRef[472] ="):]
    param = bytes(int(value, 16) for value in re.findall(r"0x([0-9A-F]{2})\b", table[:table.index("};")]))
    sector = 2048
    root, game, empty, param_sector = 23, 24, 25, 26

    def folder(own: int, parent: int, entries: list[bytes]) -> bytes:
        return b"".join([disc_record(b"\0", own, sector, True), disc_record(b"\1", parent, sector, True), *entries])

    volume = bytearray(sector)
    volume[:7] = b"\x01CD001\x01"
    volume[156:190] = disc_record(b"\0", root, sector, True)
    sectors = {
        16: volume,
        17: b"\xffCD001\x01",
        root: folder(root, root, [disc_record(b"PSP_GAME", game, sector, True)]),
        game: folder(game, root, [
            disc_record(b"ICON0.PNG;1", empty, 0, False),
            disc_record(b"PARAM.SFO;1", param_sector, len(param), False),
            disc_record(b"PIC1.PNG;1", empty, 0, False),
            disc_record(b"SYSDIR", empty, sector, True),
            disc_record(b"USRDIR", empty, sector, True),
        ]),
        empty: folder(empty, game, []),
        param_sector: param,
    }
    image = bytearray(sector * (max(sectors) + 1))
    for number, data in sectors.items():
        image[number * sector:number * sector + len(data)] = data
    return bytes(image)


def generated_sources(work: Path) -> list[Path]:
    return [*sorted(work.glob("recomp_funcs*.cpp")), work / "main.cpp"]


def compile_command(args: argparse.Namespace, work: Path, source: str) -> list[str]:
    if args.msvc:
        return [*compile_flags(args), f"/I{work}", "/c", str(work / source),
                f"/Fo{(work / source).with_suffix('.o')}"]
    return [*compile_flags(args), f"-I{work}", "-c", str(work / source),
            "-o", str((work / source).with_suffix(".o"))]


def link_command(args: argparse.Namespace, work: Path, libs: list[Path], app: Path) -> list[str]:
    objects = [str(work / source.with_suffix(".o").name) for source in generated_sources(work)]
    if args.msvc:
        return [args.cl, "/nologo", "/MD", *objects, f"/Fe{app}", "/link", "/INCREMENTAL:NO",
                *map(str, libs), "winmm.lib", "user32.lib", "gdi32.lib", "bcrypt.lib", "ole32.lib"]
    return [args.cxx, *objects, "-Wl,--start-group", *map(str, libs), "-Wl,--end-group",
            "-lpthread", "-o", str(app)]


def build_test(name: str, args: argparse.Namespace, recomp: Path, libs: list[Path]) -> str | None:
    """Recompiles and compiles a test. Returns a status only when that failed."""
    work = args.work / name.replace("/", "_")
    shutil.rmtree(work, ignore_errors=True)
    run_dir = work / "run"
    (run_dir / "anypsp_root" / "host0").mkdir(parents=True)
    source = args.suite / "tests" / name
    # The files of a test are next to the program, which AnyPSP starts from this path.
    program_dir = run_dir / "anypsp_root" / "ms0" / "PSP" / "GAME" / "HOMEBREW"
    host_dir = run_dir / "anypsp_root" / "host0" / "tests" / Path(name).parent
    for folder in (program_dir, host_dir):
        shutil.copytree(source.parent, folder, dirs_exist_ok=True, ignore=shutil.ignore_patterns("*.iso"))
    # Some tests in subfolders use the modules and sound files of the folder above.
    if len(Path(name).parts) > 3:
        host_dir.parent.mkdir(parents=True, exist_ok=True)
        for used in [*source.parent.parent.glob("*.prx"), *source.parent.parent.glob("*.at3")]:
            for folder in (host_dir.parent, program_dir.parent):
                shutil.copyfile(used, folder / used.name)
    # The sound tests also use files of the groups next to theirs.
    if name.startswith("audio/audiocodec/"):
        for used in [*source.parent.parent.glob("atrac/*.at3"), *source.parent.parent.glob("mp3/*.mp3")]:
            for folder in (host_dir.parent, program_dir.parent):
                (folder / used.parent.name).mkdir(exist_ok=True)
                shutil.copyfile(used, folder / used.parent.name / used.name)
    if name.startswith("umd/"):
        (run_dir / "anypsp_root" / "disc0.iso").write_bytes(make_disc(args.suite))

    def step(command: list[str], log: str, timeout: int) -> bool:
        with open(work / log, "wb") as out:
            try:
                return subprocess.run(command, stdout=out, stderr=out, timeout=timeout,
                                      env=args.env, creationflags=LOW_PRIORITY).returncode == 0
            except subprocess.TimeoutExpired:
                return False

    if not step([str(recomp), str(source.with_suffix(".prx")), "--out", str(work)], "recomp.log", 120):
        return "RECOMP"
    app = work / ("app.exe" if args.msvc else "app")
    # The generated code of a test rarely changes, so its object files are kept by content.
    for generated in (path.name for path in generated_sources(work)):
        key = hashlib.sha256(args.compiler_digest + (work / "recomp_funcs.hpp").read_bytes()
                             + (work / generated).read_bytes())
        for header in sorted(included_headers(work / "recomp_funcs.hpp")
                             | included_headers(work / generated)):
            key.update(header.as_posix().encode() + header.read_bytes())
        digest = key.hexdigest()
        cached = args.cache / f"{digest}.o"
        built = (work / generated).with_suffix(".o")
        if not cached.exists():
            if not step(compile_command(args, work, generated), "compile.log", 600):
                return "COMPILE"
            partial = args.cache / f"{name.replace('/', '_')}-{generated}.partial"
            shutil.copyfile(built, partial)
            try:
                os.replace(partial, cached)
            except PermissionError:  # Windows: another test with the same code is storing or reading it right now
                remove(partial)
        else:
            shutil.copyfile(cached, built)
            os.utime(cached)
    if not step(link_command(args, work, libs, app), "link.log", 600):
        return "COMPILE"
    return None


def remove(path: Path) -> None:
    """Deletes a file. Windows can keep a program locked for a moment after it ended."""
    for _ in range(20):
        try:
            path.unlink(missing_ok=True)
            return
        except PermissionError:
            time.sleep(0.25)
    print(f"Could not delete {path}", file=sys.stderr)


def remove_programs(name: str, args: argparse.Namespace) -> None:
    """Deletes what was built for a test. Its output stays."""
    work = args.work / name.replace("/", "_")
    remove(work / ("app.exe" if args.msvc else "app"))
    for pattern in ("*.cpp", "*.o"):
        for generated in work.glob(pattern):
            remove(generated)


def shrink_cache(folder: Path) -> None:
    """Deletes the object files that were not used for the longest time."""
    files = sorted(((entry.stat().st_mtime, entry.stat().st_size, entry.path) for entry in os.scandir(folder)),
                   reverse=True)
    total = 0
    for _, size, path in files:
        total += size
        if total > CACHE_LIMIT:
            remove(Path(path))


def partner_of(name: str) -> str | None:
    """Tests for two consoles are two programs, which run at the same time."""
    for own, other in (("_host", "_client"), ("_client", "_host")):
        if "/pair/" in name and name.endswith(own):
            return name.removesuffix(own) + other
    return None


def group_partners(names: list[str]) -> list[list[str]]:
    groups = [[n, partner_of(n)] if partner_of(n) in names else [n] for n in names]
    return [g for g in groups if g[0] == min(g)]


# Recorded with an access point around. "here" makes one whose network is only this computer. lan_host also looks up names, so
# without a connection it fails.
NEED_ACCESS_POINT = {"net/inet/pair/lan_client", "net/inet/pair/lan_host",
                     "net/adhoc/apctl", "net/inet/apscan", "net/inet/apscan2", "net/inet/offline"}


def run_together(names: list[str], args: argparse.Namespace) -> dict[str, str]:
    # Each uses 8 ports. The process number keeps two runs at the same time apart.
    port = 20000 + (os.getpid() * 97 + next(NETWORKS)) % 2500 * 8
    env = dict(os.environ, ANYPSP_ADHOC=str(port))
    if NEED_ACCESS_POINT.intersection(names):
        env["ANYPSP_INTERNET"] = "here"
    with concurrent.futures.ThreadPoolExecutor(len(names)) as pool:
        return dict(zip(names, pool.map(lambda n: run_test(n, args, env), names)))


def run_test(name: str, args: argparse.Namespace, env: dict[str, str]) -> str:
    work = args.work / name.replace("/", "_")
    run_dir = work / "run"
    source = args.suite / "tests" / name
    app = work / ("app.exe" if args.msvc else "app")
    output = work / "output.txt"
    remove(output)  # programs append to it, also when a test runs again
    code = None
    with open(work / "stdout.txt", "wb") as out, open(work / "stderr.txt", "wb") as err:
        try:
            code = subprocess.run([str(app), "--confirm-deletes"], cwd=run_dir, stdout=out, stderr=err,
                                  env=dict(env, ANYPSP_TEST_OUTPUT=str(output)), timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            pass
    if not args.keep and not args.repeat:
        remove_programs(name, args)

    written = run_dir / "anypsp_root" / "host0" / "__testoutput.txt"
    if not output.exists() and written.exists():
        shutil.copy(written, output)
    actual = lines(output.read_bytes()) if output.exists() else []
    expected = lines(source.with_suffix(".expected").read_bytes())
    diff = "\n".join(difflib.unified_diff(expected, actual, "expected", "actual", lineterm="", n=1))
    (work / "diff.txt").write_text(diff, encoding="utf-8")
    if not diff:
        return "PASS"
    if code is None:
        return "TIMEOUT"
    if code != 0:
        return "CRASH"
    return "FAIL" if actual else "NOOUT"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("filters", nargs="*", help="test name prefixes, all tests when empty")
    parser.add_argument("--build", type=Path, default=REPO / "build")
    parser.add_argument("--suite", type=Path, default=REPO / "build" / "pspautotests")
    parser.add_argument("--work", type=Path, default=REPO / "build" / "pspautotests-run")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 1) * 3 // 4),
                        help="tests to compile at the same time; the default leaves cores free")
    parser.add_argument("--run-jobs", type=int, default=max(1, (os.cpu_count() or 1) // 4),
                        help="tests to run at the same time; timing tests need idle cores")
    parser.add_argument("--timeout", type=int, default=15, help="seconds a test may run")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "cl" if os.name == "nt" else "g++"),
                        help="host compiler; `cl` uses the installed Visual Studio")
    parser.add_argument("--opt", default="-O0")
    parser.add_argument("--repeat", type=int, default=0,
                        help="run tests that lost their pass up to this many times more, one at a time")
    parser.add_argument("--keep", action="store_true", help="keep generated code and programs")
    parser.add_argument("--json", type=Path, help="write the results to this file")
    parser.add_argument("--baseline", type=Path,
                        help="earlier --json file: exit with an error if a test stopped passing")
    args = parser.parse_args()
    args.build, args.suite, args.work = (p.resolve() for p in (args.build, args.suite, args.work))

    if not args.suite.exists():
        fetch_suite(args.suite)
    recomp = find_one(args.build, "anypsp-recomp.exe" if os.name == "nt" else "anypsp-recomp*")
    args.msvc = Path(args.cxx).stem.lower() == "cl"
    args.env = msvc_environment() if args.msvc else None
    if args.msvc:
        path = next((v for k, v in args.env.items() if k.upper() == "PATH"), None)
        args.cl = shutil.which("cl", path=path) or sys.exit("cl.exe not found")
        libs = sorted([*args.build.glob("Release/anypsp_*.lib"), *args.build.glob("third_party/*/Release/anypsp_*.lib")])
    else:
        libs = sorted(args.build.rglob("libanypsp_*.a"))
    args.cache = args.work.with_name(args.work.name + "-objects")
    args.cache.mkdir(parents=True, exist_ok=True)
    args.compiler_digest = compiler_digest(args)
    names = find_tests(args.suite, args.filters)
    results: dict[str, str] = {}
    # Programs start only after all compilers have finished: many tests measure time.
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        builds = pool.map(lambda n: build_test(n, args, recomp, libs), names)
        for count, (name, failure) in enumerate(zip(names, builds), 1):
            if count % 25 == 0 or count == len(names):
                print(f"Built {count} of {len(names)}", flush=True)
            if failure:
                results[name] = failure
                print(f"{failure:8} {name}", flush=True)
    shrink_cache(args.cache)
    built = [n for n in names if n not in results]
    with concurrent.futures.ThreadPoolExecutor(args.run_jobs) as pool:
        futures = [pool.submit(run_together, group, args) for group in group_partners(built)]
        for future in concurrent.futures.as_completed(futures):
            for name, status in future.result().items():
                results[name] = status
                print(f"{status:8} {name}", flush=True)

    before = json.loads(args.baseline.read_text()) if args.baseline else {}
    lost_pass = lambda group: any(before.get(n) == "PASS" and results[n] != "PASS" for n in group)
    for group in group_partners(sorted(built)):
        for _ in range(args.repeat):
            if not lost_pass(group):
                break
            for name, status in run_together(group, args).items():
                results[name] = status
                print(f"{status:8} {name} (again)", flush=True)
    if args.repeat and not args.keep:
        for name in built:
            remove_programs(name, args)

    groups: dict[str, collections.Counter] = collections.defaultdict(collections.Counter)
    for name, status in results.items():
        groups[name.split("/")[0]][status] += 1
        groups["total"][status] += 1
    print("\n| Group | Tests | Pass | Fail | Crash | Other |\n|---|---|---|---|---|---|")
    for group in sorted(groups, key=lambda g: (g == "total", g)):
        count = groups[group]
        total = sum(count.values())
        other = total - count["PASS"] - count["FAIL"] - count["CRASH"]
        print(f"| {group} | {total} | {count['PASS']} | {count['FAIL']} | {count['CRASH']} | {other} |")
    if args.json:
        args.json.write_text(json.dumps(dict(sorted(results.items())), indent=1) + "\n")
    if args.baseline:
        lost = [n for n, s in before.items() if s == "PASS" and results.get(n, "PASS") != "PASS"]
        for name in lost:
            print(f"No longer passes: {name} ({results[name]})")
        return 1 if lost else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())

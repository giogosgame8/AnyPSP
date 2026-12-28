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
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

SUITE_URL = "https://github.com/hrydgard/pspautotests.git"
SUITE_COMMIT = "59f23c0"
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


def run_test(name: str, args: argparse.Namespace, recomp: Path, libs: list[Path]) -> str:
    work = args.work / name.replace("/", "_")
    shutil.rmtree(work, ignore_errors=True)
    run_dir = work / "run"
    (run_dir / "anypsp_root" / "host0").mkdir(parents=True)
    source = args.suite / "tests" / name

    def step(command: list[str], log: str, timeout: int) -> bool:
        with open(work / log, "wb") as out:
            try:
                return subprocess.run(command, stdout=out, stderr=out, timeout=timeout).returncode == 0
            except subprocess.TimeoutExpired:
                return False

    if not step([str(recomp), str(source.with_suffix(".prx")), "--out", str(work)], "recomp.log", 120):
        return "RECOMP"
    app = work / "app"
    compile_command = [
        args.cxx, "-std=c++20", args.opt, f"-I{REPO / 'core'}", f"-I{work}",
        str(work / "recomp_funcs.cpp"), str(work / "main.cpp"),
        "-Wl,--start-group", *map(str, libs), "-Wl,--end-group", "-lpthread", "-o", str(app),
    ]
    if not step(compile_command, "compile.log", 600):
        return "COMPILE"

    output = work / "output.txt"
    env = dict(os.environ, ANYPSP_TEST_OUTPUT=str(output))
    code = None
    with open(work / "stdout.txt", "wb") as out, open(work / "stderr.txt", "wb") as err:
        try:
            code = subprocess.run([str(app)], cwd=run_dir, stdout=out, stderr=err, env=env,
                                  timeout=args.timeout).returncode
        except subprocess.TimeoutExpired:
            pass
    if not args.keep:
        app.unlink(missing_ok=True)
        for generated in work.glob("*.cpp"):
            generated.unlink()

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
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--timeout", type=int, default=15, help="seconds a test may run")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "g++"))
    parser.add_argument("--opt", default="-O0")
    parser.add_argument("--keep", action="store_true", help="keep generated code and programs")
    parser.add_argument("--json", type=Path, help="write the results to this file")
    parser.add_argument("--baseline", type=Path,
                        help="earlier --json file: exit with an error if a test stopped passing")
    args = parser.parse_args()
    args.build, args.suite, args.work = (p.resolve() for p in (args.build, args.suite, args.work))

    if not args.suite.exists():
        fetch_suite(args.suite)
    recomp = find_one(args.build, "anypsp-recomp*")
    libs = sorted(args.build.rglob("libanypsp_*.a"))
    names = find_tests(args.suite, args.filters)
    results: dict[str, str] = {}
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        futures = {pool.submit(run_test, n, args, recomp, libs): n for n in names}
        for future in concurrent.futures.as_completed(futures):
            results[futures[future]] = future.result()
            print(f"{results[futures[future]]:8} {futures[future]}", flush=True)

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
        before = json.loads(args.baseline.read_text())
        lost = [n for n, s in before.items() if s == "PASS" and results.get(n, "PASS") != "PASS"]
        for name in lost:
            print(f"No longer passes: {name} ({results[name]})")
        return 1 if lost else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())

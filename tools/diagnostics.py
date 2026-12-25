#!/usr/bin/env python3
"""AnyPSP diagnostics CLI for inspecting structured JSON run/crash reports."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any


def load_report(path: Path) -> dict[str, Any]:
    with path.open("r", encoding="utf-8") as f:
        return json.load(f)


def build_summary(report: dict[str, Any]) -> dict[str, Any]:
    err = report.get("error", {})
    guest = report.get("guest", {})
    stats = report.get("stats", {})
    return {
        "schema_version": report.get("schema_version", 1),
        "timestamp": report.get("timestamp", ""),
        "status": report.get("status", "unknown"),
        "error_kind": err.get("kind", ""),
        "message": err.get("message", ""),
        "module": err.get("module", ""),
        "nid": err.get("nid", ""),
        "symbol_hint": err.get("symbol_hint", ""),
        "pc": guest.get("pc", ""),
        "ra": guest.get("ra", ""),
        "call_stack_depth": len(guest.get("call_stack", [])),
        "stats": stats,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="diagnostics.py",
        description="Inspect AnyPSP structured JSON run and crash reports.",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    summary_cmd = sub.add_parser("summary", help="Summarize a JSON diagnostic report")
    summary_cmd.add_argument("report", type=Path, help="Path to JSON report file")
    summary_cmd.add_argument("--json", action="store_true", help="Emit summary as JSON")

    args = parser.parse_args(argv)
    if not args.report.exists():
        print(f"Error: report file not found: {args.report}", file=sys.stderr)
        return 1

    report = load_report(args.report)
    summary = build_summary(report)

    if args.json:
        print(json.dumps(summary, indent=2))
    else:
        print(f"Status:       {summary['status']}")
        print(f"Error Kind:   {summary['error_kind']}")
        print(f"Message:      {summary['message']}")
        if summary["module"] or summary["nid"]:
            hint = f" ({summary['symbol_hint']})" if summary["symbol_hint"] else ""
            print(f"Target NID:   {summary['module']} {summary['nid']}{hint}")
        print(f"Guest PC/RA:  {summary['pc']} / {summary['ra']}")
        print(f"Call Depth:   {summary['call_stack_depth']}")
        print(f"Stats:        {summary['stats']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

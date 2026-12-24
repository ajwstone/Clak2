#!/usr/bin/env python3
"""
CLAK2 Deterministic Host Test Coverage Gate (GCC gcov JSON).

Aggregates line and branch coverage across portable firmware headers/sources
under `firmware/inc/` and `firmware/src/` from `*.gcda` files emitted by the
`host-coverage` build preset (excluding vendored `ext/googletest/`).
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from collections import defaultdict
from pathlib import Path


def collect_coverage(
    build_dir: Path, fw_root: Path
) -> tuple[dict[str, dict[int, int]], dict[str, dict[tuple[int, int], int]]]:
    gcda_files = sorted(
        p for p in build_dir.rglob("*.gcda") if "googletest" not in p.parts
    )
    if not gcda_files:
        raise RuntimeError(
            f"No non-googletest .gcda files found under {build_dir}. "
            "Build and run `ctest --preset host-coverage` first."
        )

    line_counts: dict[str, dict[int, int]] = defaultdict(lambda: defaultdict(int))
    branch_counts: dict[str, dict[tuple[int, int], int]] = defaultdict(
        lambda: defaultdict(int)
    )

    for gcda in gcda_files:
        res = subprocess.run(
            ["gcov", "--branch-probabilities", "--json-format", "--stdout", str(gcda)],
            cwd=str(gcda.parent),
            capture_output=True,
            text=True,
            check=False,
        )
        if res.returncode != 0:
            stderr = res.stderr.strip() or res.stdout.strip()
            raise RuntimeError(f"gcov failed for {gcda}: {stderr}")
        if not res.stdout.strip():
            continue

        data = json.loads(res.stdout)
        for file_entry in data.get("files", []):
            fp = Path(file_entry["file"]).resolve()
            if not fp.is_relative_to(fw_root):
                continue
            rel = fp.relative_to(fw_root).as_posix()
            if not (rel.startswith("inc/") or rel.startswith("src/")):
                continue
            for ln in file_entry.get("lines", []):
                lno = int(ln["line_number"])
                cnt = int(ln["count"])
                if cnt > line_counts[rel][lno]:
                    line_counts[rel][lno] = cnt
                elif lno not in line_counts[rel]:
                    line_counts[rel][lno] = 0
                for idx, br in enumerate(ln.get("branches", [])):
                    key = (lno, idx)
                    bcnt = int(br["count"])
                    if bcnt > branch_counts[rel][key]:
                        branch_counts[rel][key] = bcnt
                    elif key not in branch_counts[rel]:
                        branch_counts[rel][key] = 0

    if not line_counts:
        raise RuntimeError(
            f"No coverage entries matched firmware inc/ or src/ under {build_dir}."
        )
    return line_counts, branch_counts


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Enforce minimum line and branch coverage on CLAK2 host tests."
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=Path("build_cov"),
        help="Coverage build directory containing .gcda files (default: build_cov)",
    )
    parser.add_argument(
        "--min-line",
        type=float,
        default=95.0,
        help="Minimum aggregate line coverage percent (default: 95.0)",
    )
    parser.add_argument(
        "--min-branch",
        type=float,
        default=80.0,
        help="Minimum aggregate branch coverage percent (default: 80.0)",
    )
    parser.add_argument(
        "--summary-only",
        action="store_true",
        help="Print single-line summary only",
    )
    parser.add_argument(
        "--details",
        action="store_true",
        help="Print per-file coverage breakdown and uncovered lines",
    )
    args = parser.parse_args()

    fw_root = Path(__file__).resolve().parent.parent
    build_dir = args.build_dir
    if not build_dir.is_absolute():
        build_dir = (Path.cwd() / build_dir).resolve()
    if not build_dir.exists():
        print(f"ERROR: Coverage build directory not found: {build_dir}", file=sys.stderr)
        sys.exit(1)

    try:
        line_counts, branch_counts = collect_coverage(build_dir, fw_root)
    except RuntimeError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        sys.exit(1)

    tot_lh = sum(sum(1 for c in ls.values() if c > 0) for ls in line_counts.values())
    tot_lt = sum(len(ls) for ls in line_counts.values())
    tot_bh = sum(sum(1 for c in bs.values() if c > 0) for bs in branch_counts.values())
    tot_bt = sum(len(bs) for bs in branch_counts.values())

    line_pct = (100.0 * tot_lh / tot_lt) if tot_lt else 100.0
    branch_pct = (100.0 * tot_bh / tot_bt) if tot_bt else 100.0
    num_files = len(line_counts)

    summary = (
        f"Lines: {tot_lh}/{tot_lt} ({line_pct:.1f}%, min {args.min_line:.1f}%), "
        f"Branches: {tot_bh}/{tot_bt} ({branch_pct:.1f}%, min {args.min_branch:.1f}%) "
        f"across {num_files} files"
    )

    if args.details and not args.summary_only:
        print(f"{'File':<52} {'Lines':>11} {'Line%':>7} {'Branches':>11} {'Br%':>7}")
        print("-" * 92)
        for rel in sorted(line_counts.keys()):
            ls = line_counts[rel]
            lt = len(ls)
            lh = sum(1 for c in ls.values() if c > 0)
            bs = branch_counts[rel]
            bt = len(bs)
            bh = sum(1 for c in bs.values() if c > 0)
            lp = (100.0 * lh / lt) if lt else 100.0
            bp = (100.0 * bh / bt) if bt else 100.0
            print(f"{rel:<52} {lh:>5}/{lt:<5} {lp:>6.1f}% {bh:>5}/{bt:<5} {bp:>6.1f}%")
        print("-" * 92)
        print(
            f"{'TOTAL (instrumented inc/ + src/)':<52} "
            f"{tot_lh:>5}/{tot_lt:<5} {line_pct:>6.1f}% "
            f"{tot_bh:>5}/{tot_bt:<5} {branch_pct:>6.1f}%"
        )
        print("\nUncovered lines:")
        for rel in sorted(line_counts.keys()):
            missed = sorted(lno for lno, c in line_counts[rel].items() if c == 0)
            if missed:
                preview = missed[:25]
                suffix = " ..." if len(missed) > 25 else ""
                print(f"  {rel} ({len(missed)}): {preview}{suffix}")
    elif args.summary_only:
        print(summary)
    else:
        print("=== CLAK2 Host Test Coverage Gate ===")
        print(f"  {summary}")

    errors: list[str] = []
    if line_pct < args.min_line:
        errors.append(
            f"Line coverage {line_pct:.1f}% is below minimum {args.min_line:.1f}%"
        )
    if branch_pct < args.min_branch:
        errors.append(
            f"Branch coverage {branch_pct:.1f}% is below minimum {args.min_branch:.1f}%"
        )

    if errors:
        print(f"ERROR: {'; '.join(errors)}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""
Antigravity PostToolUse auto-formatter hook for CLAK2 C/C++ files.
"""

import json
import shutil
import subprocess
import sys
from pathlib import Path

CPP_SUFFIXES = {".hpp", ".h", ".cpp", ".c"}
ALLOWED_TOP_DIRS = {"inc", "src", "test"}


def resolve_edited_path(payload: dict) -> Path | None:
    if payload.get("error"):
        return None
    tool_call = payload.get("toolCall") or {}
    args = tool_call.get("args") or {}
    raw_path = (
        args.get("Path")
        or args.get("AbsolutePath")
        or args.get("TargetFile")
        or ""
    )
    if not isinstance(raw_path, str) or not raw_path:
        return None

    workspaces = [Path(p).resolve() for p in (payload.get("workspacePaths") or []) if p]
    if not workspaces:
        workspaces = [Path(__file__).resolve().parents[2]]

    base_cwd = Path(payload.get("cwd") or workspaces[0]).resolve()
    p = Path(raw_path)
    candidate = p.resolve() if p.is_absolute() else (base_cwd / p).resolve()
    if candidate.suffix not in CPP_SUFFIXES or not candidate.is_file():
        return None

    for ws in workspaces:
        if candidate.is_relative_to(ws):
            rel_parts = candidate.relative_to(ws).parts
            if rel_parts and rel_parts[0] in ALLOWED_TOP_DIRS:
                return candidate
            if (
                len(rel_parts) >= 2
                and rel_parts[0] == "firmware"
                and rel_parts[1] in ALLOWED_TOP_DIRS
            ):
                return candidate
    return None


def main() -> int:
    try:
        payload = json.load(sys.stdin)
    except Exception:
        print("{}")
        return 0

    target = resolve_edited_path(payload)
    clang_format = shutil.which("clang-format")
    if target is not None and clang_format is not None:
        subprocess.run(
            [clang_format, "-i", "--style=file", str(target)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )

    print("{}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""
Antigravity PreToolUse context-flood & normative-specification guard for CLAK2.

Enforces:
1. Context-flood prevention ("decision": "deny"):
   - Blocks direct read_file / view_file on *.pdf files (use firmware/scripts/query_hardware_docs.py).
   - Blocks unbounded pdftotext without -l <page> in run_command.
2. One-way epistemic authority ("decision": "force_ask"):
   - Prompts the human before modifying normative specs (firmware/docs/reqs.md,
     firmware/docs/bench_verification.md).
"""

import json
import re
import sys
from pathlib import Path

NORMATIVE_REL_PATHS = {
    "firmware/docs/reqs.md",
    "firmware/docs/bench_verification.md",
    "docs/reqs.md",
    "docs/bench_verification.md",
}


def _extract_target_rel_path(payload: dict, raw_path: str) -> str | None:
    if not raw_path:
        return None
    workspaces = [
        Path(p).resolve() for p in (payload.get("workspacePaths") or []) if p
    ]
    if not workspaces:
        workspaces = [Path(__file__).resolve().parents[2]]
    base_cwd = Path(payload.get("cwd") or workspaces[0]).resolve()
    p = Path(raw_path)
    cand = p.resolve() if p.is_absolute() else (base_cwd / p).resolve()
    for ws in workspaces:
        if cand.is_relative_to(ws):
            return cand.relative_to(ws).as_posix()
    norm = raw_path.replace("\\", "/").lstrip("./")
    for rel in NORMATIVE_REL_PATHS:
        if norm == rel or norm.endswith("/" + rel):
            return rel
    return None


def evaluate_tool_call(payload: dict) -> dict:
    tool_call = payload.get("toolCall") or {}
    tool_name = str(tool_call.get("name") or "").lower()
    args = tool_call.get("args") or {}
    raw_path = str(
        args.get("Path")
        or args.get("AbsolutePath")
        or args.get("TargetFile")
        or ""
    ).strip()

    if "read" in tool_name or "view" in tool_name:
        if raw_path.lower().endswith(".pdf"):
            return {
                "decision": "deny",
                "reason": (
                    "Direct read_file on PDF files is blocked to prevent context "
                    "flooding. Use `python3 firmware/scripts/query_hardware_docs.py` instead."
                ),
            }

    if any(k in tool_name for k in ("edit", "write", "replace")):
        rel = _extract_target_rel_path(payload, raw_path)
        if rel in NORMATIVE_REL_PATHS:
            return {
                "decision": "force_ask",
                "reason": (
                    f"Normative specification edit requested (`{rel}`). Confirm this "
                    "change reflects an approved external hardware/product "
                    "requirement rather than reverse-fitting the spec to code."
                ),
            }

    if tool_name == "run_command":
        cmd = str(args.get("CommandLine") or "")
        if "pdftotext" in cmd and "index_hardware_docs.py" not in cmd:
            has_last_page = bool(re.search(r"(?:^|\s)-l\s+\d+\b", cmd))
            if not has_last_page:
                return {
                    "decision": "deny",
                    "reason": (
                        "Unbounded `pdftotext` without `-f <N> -l <M>` is blocked. "
                        "Use `python3 firmware/scripts/query_hardware_docs.py` instead."
                    ),
                }

    return {"decision": "allow"}


def main() -> int:
    try:
        payload = json.load(sys.stdin)
    except Exception:
        print(json.dumps({"decision": "allow"}))
        return 0

    print(json.dumps(evaluate_tool_call(payload)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

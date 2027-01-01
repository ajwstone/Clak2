#!/usr/bin/env python3
"""
Context-Bounded Hardware Reference PDF Query CLI for CLAK2 Firmware.

Provides strictly capped subcommands (`list`, `toc`, `search`, `page`, `render`)
over `.cache/hw_docs.sqlite` so agents can verify STM32H7B0 RM0455, DS13196,
PM0253, IC datasheets, and schematics without ever flooding LLM context.
"""

import argparse
import re
import shutil
import sqlite3
import subprocess
import sys
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
PROJECT_ROOT = SCRIPT_DIR.parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import index_hardware_docs as indexer  # noqa: E402

MAX_PAGE_SPAN = 2
MAX_SEARCH_HITS = 10
MAX_TOC_HITS = 40
MAX_PAGE_OUTPUT_CHARS = 9000


def sanitize_fts_query(raw: str) -> str:
    """Converts arbitrary register/section queries into safe SQLite FTS5 syntax."""
    tokens: list[str] = []
    # Preserve explicit double-quoted phrases while tokenizing unquoted words.
    for m in re.finditer(r'"([^"]+)"|(\S+)', raw.strip()):
        quoted, word = m.group(1), m.group(2)
        if quoted is not None:
            clean_phrase = re.sub(r'["\x00]', " ", quoted).strip()
            if clean_phrase:
                tokens.append(f'"{clean_phrase}"')
            continue
        assert word is not None
        upper = word.upper()
        if upper in {"OR", "AND", "NOT"}:
            tokens.append(upper)
            continue
        # Prefix wildcard e.g. COMP*
        if re.match(r"^[A-Za-z0-9]+[*]$", word):
            tokens.append(word)
            continue
        # Clean punctuation / underscores into quoted phrase tokens (e.g. COMP_CFGR1 -> "COMP CFGR1").
        parts = re.findall(r"[A-Za-z0-9]+", word)
        if not parts:
            continue
        if len(parts) == 1:
            tokens.append(f'"{parts[0]}"')
        else:
            tokens.append(f'"{" ".join(parts)}"')
    return " ".join(tokens)


def ensure_db(db_path: Path, ref_dir: Path) -> sqlite3.Connection:
    needs_build = not db_path.is_file()
    pdfs = sorted(ref_dir.glob("*.pdf")) if ref_dir.exists() else []
    if not needs_build and pdfs:
        db_mtime = db_path.stat().st_mtime
        if any(p.stat().st_mtime > db_mtime for p in pdfs):
            needs_build = True

    if needs_build:
        if not pdfs:
            raise FileNotFoundError(
                f"No indexed database at {db_path} and no PDFs in {ref_dir}."
            )
        indexer.build_index(
            ref_dir=ref_dir,
            db_path=db_path,
            manifest_path=ref_dir / "manifest.json",
            quiet=True,
        )
    return sqlite3.connect(str(db_path))


def cmd_list(conn: sqlite3.Connection) -> int:
    rows = conn.execute(
        "SELECT doc_id, page_count, revision, title, filename FROM docs ORDER BY doc_id"
    ).fetchall()
    if not rows:
        print("No documents indexed.")
        return 1
    print("Indexed Hardware Reference Documents:")
    for doc_id, pages, rev, title, fname in rows:
        print(f"  [{doc_id}] {pages} pages | {rev} | {title} ({fname})")
    return 0


def cmd_toc(conn: sqlite3.Connection, doc_id: str, filt: str | None, limit: int) -> int:
    capped = min(max(limit, 1), MAX_TOC_HITS)
    doc = doc_id.upper()
    if filt:
        like = f"%{filt}%"
        rows = conn.execute(
            """
            SELECT section_num, heading, page_num
            FROM toc
            WHERE doc_id = ? AND (heading LIKE ? OR section_num LIKE ?)
            ORDER BY page_num, section_num
            LIMIT ?
            """,
            (doc, like, like, capped),
        ).fetchall()
    else:
        rows = conn.execute(
            """
            SELECT section_num, heading, page_num
            FROM toc
            WHERE doc_id = ?
            ORDER BY page_num, section_num
            LIMIT ?
            """,
            (doc, capped),
        ).fetchall()

    if not rows:
        print(f"No TOC headings matched in {doc} for filter={filt!r}.")
        return 0
    for sec, heading, pg in rows:
        print(f"[{doc} p.{pg}] {sec}  {heading}")
    return 0


def cmd_search(
    conn: sqlite3.Connection, query: str, doc_id: str | None, limit: int
) -> int:
    capped = min(max(limit, 1), MAX_SEARCH_HITS)
    fts_q = sanitize_fts_query(query)
    if not fts_q:
        print("Empty search query.", file=sys.stderr)
        return 1

    params: tuple = (fts_q, doc_id.upper(), capped) if doc_id else (fts_q, capped)
    doc_clause = "AND doc_id = ?" if doc_id else ""
    sql = f"""
        SELECT
            doc_id,
            page_num,
            section,
            snippet(pages_fts, 3, '<<', '>>', ' ... ', 28)
        FROM pages_fts
        WHERE pages_fts MATCH ? {doc_clause}
        ORDER BY bm25(pages_fts, 0.0, 0.0, 4.0, 1.0)
        LIMIT ?
    """
    rows = conn.execute(sql, params).fetchall()
    if not rows:
        print(f"No matches for query: {query!r} (FTS5: {fts_q})")
        return 0

    for d_id, pg, sec, snip in rows:
        clean_snip = re.sub(r"\s+", " ", snip).strip()
        print(f"[{d_id} p.{pg} | {sec}]")
        print(f"  {clean_snip}")
    return 0


def cmd_page(conn: sqlite3.Connection, doc_id: str, page: int, span: int) -> int:
    if span < 1 or span > MAX_PAGE_SPAN:
        print(
            f"ERROR: --span must be between 1 and {MAX_PAGE_SPAN} (got {span}) to prevent context flooding.",
            file=sys.stderr,
        )
        return 2

    doc = doc_id.upper()
    meta = conn.execute(
        "SELECT page_count, revision FROM docs WHERE doc_id = ?", (doc,)
    ).fetchone()
    if not meta:
        print(f"ERROR: Unknown doc_id '{doc}'. Run 'list' first.", file=sys.stderr)
        return 1

    total_pages, rev = meta
    if page < 1 or page > total_pages:
        print(
            f"ERROR: Page {page} out of range for {doc} (1..{total_pages}).",
            file=sys.stderr,
        )
        return 1

    end_page = min(total_pages, page + span - 1)
    rows = conn.execute(
        """
        SELECT page_num, section, content
        FROM pages
        WHERE doc_id = ? AND page_num BETWEEN ? AND ?
        ORDER BY page_num
        """,
        (doc, page, end_page),
    ).fetchall()

    chunks: list[str] = []
    for pg, sec, content in rows:
        # Collapse runs of >=3 blank lines for compact readability while keeping table columns intact.
        compact = re.sub(r"\n{3,}", "\n\n", content.rstrip())
        chunks.append(f"=== [{doc} ({rev}) — Page {pg}/{total_pages} | {sec}] ===\n{compact}")

    output = "\n\n".join(chunks)
    if len(output) > MAX_PAGE_OUTPUT_CHARS:
        output = (
            output[:MAX_PAGE_OUTPUT_CHARS]
            + f"\n... [truncated at {MAX_PAGE_OUTPUT_CHARS} chars; query 1 page at a time]"
        )
    print(output)
    return 0


def cmd_render(
    conn: sqlite3.Connection,
    ref_dir: Path,
    doc_id: str,
    page: int,
    out_dir: Path,
    dpi: int,
) -> int:
    pdftoppm = shutil.which("pdftoppm")
    if not pdftoppm:
        print("ERROR: 'pdftoppm' not found on PATH.", file=sys.stderr)
        return 1

    doc = doc_id.upper()
    row = conn.execute(
        "SELECT filename, page_count FROM docs WHERE doc_id = ?", (doc,)
    ).fetchone()
    if not row:
        print(f"ERROR: Unknown doc_id '{doc}'.", file=sys.stderr)
        return 1

    filename, total_pages = row
    if page < 1 or page > total_pages:
        print(
            f"ERROR: Page {page} out of range for {doc} (1..{total_pages}).",
            file=sys.stderr,
        )
        return 1

    pdf_path = ref_dir / filename
    if not pdf_path.is_file():
        print(f"ERROR: Source PDF missing at {pdf_path}.", file=sys.stderr)
        return 1

    out_dir.mkdir(parents=True, exist_ok=True)
    prefix = out_dir / f"{doc.lower()}_p{page:04d}"
    subprocess.run(
        [
            pdftoppm,
            "-png",
            "-r",
            str(min(max(dpi, 72), 200)),
            "-f",
            str(page),
            "-l",
            str(page),
            "-singlefile",
            str(pdf_path),
            str(prefix),
        ],
        check=True,
    )
    png_path = Path(f"{prefix}.png")
    print(f"Rendered single page [{doc} p.{page}/{total_pages}] -> {png_path}")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Query indexed CLAK2 hardware PDFs without context flooding."
    )
    parser.add_argument("--db", type=Path, default=indexer.DEFAULT_DB_PATH)
    parser.add_argument("--ref-dir", type=Path, default=indexer.DEFAULT_REF_DIR)
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("list", help="List indexed reference documents")

    p_toc = sub.add_parser("toc", help="Search Table of Contents / section headings")
    p_toc.add_argument("doc_id")
    p_toc.add_argument("filter", nargs="?", default=None)
    p_toc.add_argument("--limit", type=int, default=25)

    p_search = sub.add_parser("search", help="BM25 full-text search across pages")
    p_search.add_argument("query")
    p_search.add_argument("--doc", default=None, help="Restrict to DOC_ID (e.g. RM0455, DS13196, PCM5122)")
    p_search.add_argument("--limit", type=int, default=6)

    p_page = sub.add_parser("page", help="Read 1..2 layout-preserved pages")
    p_page.add_argument("doc_id")
    p_page.add_argument("page", type=int)
    p_page.add_argument("--span", type=int, default=1, help="Pages to read (max 2)")

    p_render = sub.add_parser("render", help="Render 1 page to PNG for schematic/diagram inspection")
    p_render.add_argument("doc_id")
    p_render.add_argument("page", type=int)
    p_render.add_argument(
        "--out-dir",
        type=Path,
        default=PROJECT_ROOT / ".cache" / "hw_doc_renders",
    )
    p_render.add_argument("--dpi", type=int, default=150)

    args = parser.parse_args(argv)
    conn = ensure_db(args.db, args.ref_dir)
    try:
        if args.cmd == "list":
            return cmd_list(conn)
        if args.cmd == "toc":
            return cmd_toc(conn, args.doc_id, args.filter, args.limit)
        if args.cmd == "search":
            return cmd_search(conn, args.query, args.doc, args.limit)
        if args.cmd == "page":
            return cmd_page(conn, args.doc_id, args.page, args.span)
        if args.cmd == "render":
            return cmd_render(
                conn, args.ref_dir, args.doc_id, args.page, args.out_dir, args.dpi
            )
    finally:
        conn.close()
    return 1


if __name__ == "__main__":
    sys.exit(main())

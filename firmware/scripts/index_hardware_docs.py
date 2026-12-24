#!/usr/bin/env python3
"""
Offline Hardware Reference PDF Indexer for CLAK2 Firmware.

Extracts layout-preserved text per physical page via Poppler `pdftotext -layout`,
parses Table of Contents entries and running chapter/section headings, indexes
all pages into a gitignored SQLite FTS5 database (`.cache/hw_docs.sqlite`), and
records deterministic SHA-256 metadata in `docs/references/manifest.json`.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import sqlite3
import subprocess
import sys
from pathlib import Path

PROJECT_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_REF_DIR = PROJECT_ROOT.parent / "hardware" / "reference"
DEFAULT_DB_PATH = PROJECT_ROOT / ".cache" / "hw_docs.sqlite"
DEFAULT_MANIFEST_PATH = PROJECT_ROOT / "docs" / "references" / "manifest.json"

KNOWN_PREFIX_RE = re.compile(
    r"^([a-z]{2,6}\d{3,5}[a-z]?|pcm\d{4}|m24c\d{2}|uac\d+|audio\d+|frmts\d+)\b",
    re.IGNORECASE,
)
TOC_LINE_RE = re.compile(
    r"^\s*(\d+(?:\.\d+){0,4})\s+(.+?)\s*(?:\.\s*){3,}\s*(\d+)\s*$"
)
BODY_SEC_RE = re.compile(
    r"^\s*(\d+(?:\.\d+){1,4})\s{2,}([A-Za-z0-9][^\n]{2,115}?)\s*$"
)
CHAPTER_BANNER_RE = re.compile(
    r"^\s*([A-Z][A-Za-z0-9(),/\- ]{3,85}?)\s{4,}(?:RM\d+|ES\d+|DS\d+|PM\d+|AN\d+)\s*$"
)
REV_FOOTER_RE = re.compile(
    r"\b((?:RM|ES|DS|PM|AN|SLAS)\d+\s*-?\s*Rev\s*[0-9A-Za-z.]+(?:\s*-\s*[A-Za-z]+\s+\d{4})?)",
    re.IGNORECASE,
)


def derive_doc_id(pdf_path: Path, pages: list[str] | None = None) -> str:
    stem = pdf_path.stem
    # Strip generic leading 'ds_' / 'datasheet_' prefix if followed by a specific part name.
    stripped = re.sub(r"^(?:ds|datasheet)[-_]+", "", stem, flags=re.IGNORECASE)
    for cand in (stem, stripped):
        m = KNOWN_PREFIX_RE.match(cand)
        if m and m.group(1).upper() != "DS":
            return m.group(1).upper()
    if pages:
        m_doc = re.search(
            r"\b((?:RM|ES|DS|PM|AN|SLAS)\d{3,5}[A-Z]?)\b", "\n".join(pages[:3])
        )
        if m_doc:
            return m_doc.group(1).upper()
    slug = re.split(r"[-_\s]+", stripped or stem)[0]
    cleaned = re.sub(r"[^A-Za-z0-9]", "", slug).upper()
    return cleaned[:16] or "DOC"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def extract_pdf_title(pdf_path: Path) -> str:
    pdfinfo = shutil.which("pdfinfo")
    if pdfinfo:
        res = subprocess.run(
            [pdfinfo, str(pdf_path)],
            capture_output=True,
            text=True,
            check=False,
        )
        for line in res.stdout.splitlines():
            if line.startswith("Title:"):
                raw = line.split(":", 1)[1].strip()
                raw = re.sub(r"<[^>]+>", "", raw)
                if raw:
                    return raw
    return pdf_path.stem


def extract_pages_text(pdf_path: Path) -> list[str]:
    pdftotext = shutil.which("pdftotext")
    if not pdftotext:
        raise RuntimeError("Poppler 'pdftotext' binary not found on PATH.")
    res = subprocess.run(
        [pdftotext, "-layout", str(pdf_path), "-"],
        capture_output=True,
        text=True,
        errors="replace",
        check=True,
    )
    pages = res.stdout.split("\x0c")
    if pages and pages[-1].strip() == "":
        pages.pop()
    return pages


def extract_revision(pages: list[str]) -> str:
    sample = "\n".join(pages[:5])
    m = REV_FOOTER_RE.search(sample)
    if m:
        return re.sub(r"\s+", " ", m.group(1)).strip()
    return "unknown"


def init_schema(conn: sqlite3.Connection) -> None:
    conn.executescript(
        """
        DROP TABLE IF EXISTS docs;
        DROP TABLE IF EXISTS toc;
        DROP TABLE IF EXISTS pages;
        DROP TABLE IF EXISTS pages_fts;

        CREATE TABLE docs (
            doc_id TEXT PRIMARY KEY,
            filename TEXT NOT NULL,
            title TEXT NOT NULL,
            revision TEXT NOT NULL,
            page_count INTEGER NOT NULL,
            sha256 TEXT NOT NULL
        );

        CREATE TABLE toc (
            doc_id TEXT NOT NULL,
            section_num TEXT NOT NULL,
            heading TEXT NOT NULL,
            page_num INTEGER NOT NULL
        );
        CREATE INDEX idx_toc_doc ON toc(doc_id, page_num);

        CREATE TABLE pages (
            doc_id TEXT NOT NULL,
            page_num INTEGER NOT NULL,
            chapter TEXT NOT NULL,
            section TEXT NOT NULL,
            content TEXT NOT NULL,
            PRIMARY KEY (doc_id, page_num)
        );

        CREATE VIRTUAL TABLE pages_fts USING fts5(
            doc_id UNINDEXED,
            page_num UNINDEXED,
            section,
            content,
            tokenize='unicode61'
        );
        """
    )


def index_single_pdf(
    conn: sqlite3.Connection, pdf_path: Path, used_ids: set[str]
) -> dict:
    digest = sha256_file(pdf_path)
    title = extract_pdf_title(pdf_path)
    pages = extract_pages_text(pdf_path)
    base_id = derive_doc_id(pdf_path, pages)
    doc_id = base_id
    suffix = 2
    while doc_id in used_ids:
        doc_id = f"{base_id}_{suffix}"
        suffix += 1
    used_ids.add(doc_id)
    revision = extract_revision(pages)
    page_count = len(pages)

    toc_rows: list[tuple[str, str, str, int]] = []
    seen_toc: set[tuple[str, int]] = set()
    page_rows: list[tuple[str, int, str, str, str]] = []
    fts_rows: list[tuple[str, int, str, str]] = []

    current_chapter = ""
    current_section = ""

    for idx, page_text in enumerate(pages, start=1):
        lines = page_text.splitlines()
        is_toc_page = False
        for ln in lines[:6]:
            if ln.strip().startswith("Contents"):
                is_toc_page = True
                break
            m_chap = CHAPTER_BANNER_RE.match(ln)
            if m_chap:
                chap_cand = m_chap.group(1).strip()
                if chap_cand.lower() != "contents":
                    current_chapter = chap_cand

        for ln in lines:
            m_toc = TOC_LINE_RE.match(ln)
            if m_toc:
                sec_num, heading, target_pg_str = (
                    m_toc.group(1),
                    re.sub(r"\s+", " ", m_toc.group(2)).strip(),
                    m_toc.group(3),
                )
                target_pg = int(target_pg_str)
                if 1 <= target_pg <= page_count and (sec_num, target_pg) not in seen_toc:
                    seen_toc.add((sec_num, target_pg))
                    toc_rows.append((doc_id, sec_num, heading, target_pg))
                continue

            if not is_toc_page and ". . ." not in ln:
                m_sec = BODY_SEC_RE.match(ln)
                if m_sec:
                    sec_num = m_sec.group(1)
                    heading = re.sub(r"\s+", " ", m_sec.group(2)).strip()
                    current_section = f"{sec_num} {heading}"
                    if (sec_num, idx) not in seen_toc:
                        seen_toc.add((sec_num, idx))
                        toc_rows.append((doc_id, sec_num, heading, idx))

        effective_section = current_section or current_chapter or title
        if current_chapter and current_section and current_chapter not in current_section:
            effective_section = f"{current_chapter} | {current_section}"

        page_rows.append((doc_id, idx, current_chapter, effective_section, page_text))
        fts_rows.append((doc_id, idx, effective_section, page_text))

    conn.execute(
        "INSERT OR REPLACE INTO docs VALUES (?, ?, ?, ?, ?, ?)",
        (doc_id, pdf_path.name, title, revision, page_count, digest),
    )
    conn.executemany("INSERT INTO toc VALUES (?, ?, ?, ?)", toc_rows)
    conn.executemany("INSERT INTO pages VALUES (?, ?, ?, ?, ?)", page_rows)
    conn.executemany("INSERT INTO pages_fts VALUES (?, ?, ?, ?)", fts_rows)

    return {
        "doc_id": doc_id,
        "filename": pdf_path.name,
        "title": title,
        "revision": revision,
        "page_count": page_count,
        "sha256": digest,
    }


def build_index(
    ref_dir: Path = DEFAULT_REF_DIR,
    db_path: Path = DEFAULT_DB_PATH,
    manifest_path: Path | None = DEFAULT_MANIFEST_PATH,
    quiet: bool = False,
) -> list[dict]:
    pdfs = sorted(ref_dir.glob("*.pdf")) if ref_dir.exists() else []
    if not pdfs:
        if not quiet:
            print(f"No PDF files found in {ref_dir}", file=sys.stderr)
        return []

    db_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_db_path = db_path.with_name(f"{db_path.name}.tmp.{os.getpid()}")
    if tmp_db_path.exists():
        tmp_db_path.unlink()

    conn = sqlite3.connect(str(tmp_db_path))
    try:
        conn.execute("PRAGMA synchronous = OFF")
        conn.execute("PRAGMA journal_mode = MEMORY")
        init_schema(conn)
        manifest_docs = []
        used_ids: set[str] = set()
        for pdf_path in pdfs:
            if not quiet:
                print(f"Indexing {pdf_path.name} ...")
            meta = index_single_pdf(conn, pdf_path, used_ids)
            manifest_docs.append(meta)
            if not quiet:
                print(
                    f"  -> [{meta['doc_id']}] {meta['page_count']} pages ({meta['revision']})"
                )
        conn.commit()
    finally:
        conn.close()

    os.replace(tmp_db_path, db_path)

    if manifest_path is not None:
        manifest_path.parent.mkdir(parents=True, exist_ok=True)
        manifest_payload = {"documents": manifest_docs}
        manifest_path.write_text(
            json.dumps(manifest_payload, indent=2) + "\n", encoding="utf-8"
        )
    return manifest_docs


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Index hardware reference PDFs into SQLite FTS5."
    )
    parser.add_argument("--ref-dir", type=Path, default=DEFAULT_REF_DIR)
    parser.add_argument("--db", type=Path, default=DEFAULT_DB_PATH)
    parser.add_argument("--no-manifest", action="store_true")
    parser.add_argument("--quiet", action="store_true")
    args = parser.parse_args()

    manifest_out = None if args.no_manifest else (args.ref_dir / "manifest.json")
    docs = build_index(
        ref_dir=args.ref_dir,
        db_path=args.db,
        manifest_path=manifest_out,
        quiet=args.quiet,
    )
    return 0 if docs else 1


if __name__ == "__main__":
    sys.exit(main())

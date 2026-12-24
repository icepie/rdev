#!/usr/bin/env python3
"""Extract and validate a version section from CHANGELOG.md for GitHub Releases.

Usage:
  python3 scripts/extract-changelog.py 1.1.0
  python3 scripts/extract-changelog.py v1.1.0 --out /tmp/release-notes.md
"""
import argparse
import pathlib
import re
import sys


def extract(text: str, version: str) -> str:
    ver = version.lstrip("v")
    pattern = re.compile(
        rf"^## v{re.escape(ver)}(?:\s+\([^)]+\))?\s*$",
        re.MULTILINE,
    )
    match = pattern.search(text)
    if not match:
        raise ValueError(f"Section '## v{ver}' not found in CHANGELOG.md")

    start = match.end()
    next_heading = re.search(r"^## ", text[start:], re.MULTILINE)
    body = text[start : start + next_heading.start()] if next_heading else text[start:]
    body = body.strip()

    if "### Highlights" not in body and "### Fixes" not in body:
        raise ValueError(
            f"Section '## v{ver}' must contain '### Highlights' or '### Fixes'"
        )
    if "\u2014" in body:
        raise ValueError(f"Section '## v{ver}' contains a forbidden em-dash")

    return f"## TailRemote v{ver}\n\n{body}\n"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("version", help="Release version (e.g. 1.2.0 or v1.2.0)")
    parser.add_argument("--changelog", default="CHANGELOG.md")
    parser.add_argument("--out", help="Optional output file path")
    args = parser.parse_args()

    path = pathlib.Path(args.changelog)
    if not path.is_file():
        print(f"Error: {path} not found", file=sys.stderr)
        return 1

    try:
        notes = extract(path.read_text(encoding="utf-8"), args.version)
    except ValueError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1

    if args.out:
        pathlib.Path(args.out).write_text(notes, encoding="utf-8")
    else:
        sys.stdout.write(notes)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

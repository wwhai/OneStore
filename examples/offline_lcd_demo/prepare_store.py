"""Prepare an offline store directory from the project's example packages."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from onepkg_format import FormatError, read_package
from repo_server import build_repo


def prepare_store(output: Path) -> int:
    output = output.resolve()
    apps = (ROOT / "apps").resolve()
    if output.exists():
        raise FormatError(f"destination already exists: {output}")
    if output == apps or output.is_relative_to(apps) or apps.is_relative_to(output):
        raise FormatError("destination must not overlap the app source directory")
    output.mkdir(parents=True)
    repository = output / "repository"
    count = build_repo(apps, repository)
    for package in sorted((repository / "apps").glob("*/*.onepkg")):
        destination = output / "apps" / package.stem
        for name, content in read_package(package):
            path = destination / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)
    return count


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="new store directory; must not already exist")
    args = parser.parse_args()
    try:
        count = prepare_store(args.output)
    except (FormatError, OSError) as exc:
        parser.exit(1, f"error: {exc}\n")
    print(f"Prepared offline store with {count} applications: {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

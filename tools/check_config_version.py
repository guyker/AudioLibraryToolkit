"""Fail a release/PR check if the shipped config changed without a version bump."""

import argparse
import json
from pathlib import Path
import re
import subprocess


TEMPLATE = "AudioLibraryToolkit/config.default.json"


def version(text):
    # The repository template uses whole-line comments (installed user files need not).
    value = json.loads("\n".join(line for line in text.splitlines()
                                 if not line.lstrip().startswith("//")))["Version"]
    if not isinstance(value, str) or not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", value):
        raise ValueError(f"Expected a major.minor.patch config Version, got {value!r}")
    return tuple(map(int, value.split(".")))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", required=True, help="Git base revision")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    old = subprocess.check_output(["git", "show", f"{args.base}:{TEMPLATE}"], cwd=root,
                                  text=True, encoding="utf-8")
    new = (root / TEMPLATE).read_text(encoding="utf-8")
    if old != new and version(new) <= version(old):
        raise SystemExit(f"{TEMPLATE} changed: increment its Version and update the migration.")

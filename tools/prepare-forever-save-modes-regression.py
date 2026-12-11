#!/usr/bin/env python3
"""Compile the production MapIndex save modes without editor UI or filesystem I/O."""

import argparse
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def extract(source, start, following):
    first = source.index(start)
    return source[first:source.index(following, first + len(start))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    source = (ROOT / "src/noggit/map_index.cpp").read_text(encoding="utf-8")
    fixture = (ROOT / "tests/forever-save-modes-regression.inc").read_text(encoding="utf-8")
    declarations, tests = fixture.split("// PRODUCTION MAPINDEX SAVE METHODS")
    methods = (
        extract(source, "bool MapIndex::saveall ", "void MapIndex::save()"),
        extract(source, "bool MapIndex::saveTile(", "bool MapIndex::hasAGlobalWMO()"),
    )
    args.output.write_text("".join((declarations, *methods, tests)), encoding="utf-8")


if __name__ == "__main__":
    main()

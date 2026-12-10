#!/usr/bin/env python3
"""Read-only comparison of resolved Azeroth 31_28 assets before and after saving."""

import argparse
from collections import Counter, defaultdict
from hashlib import sha256
from pathlib import Path
import struct


FILES = (
    ("Azeroth.wdt", 775971),
    ("Azeroth.wdl", 775970),
    ("Azeroth_31_28.adt", 777727),
    ("Azeroth_31_28_tex0.adt", 777730),
    ("Azeroth_31_28_obj0.adt", 777728),
    ("Azeroth_31_28_obj1.adt", 777729),
    ("Azeroth_31_28_lod.adt", 1286973),
)

TILE_INDEX = 28 * 64 + 31
ROOT = "Azeroth_31_28.adt"
ROW_SIZES = {"MDDF": 36, "MODF": 64, "MLDD": 36, "MLMD": 40}


def asset_directory(path):
    nested = path / "World" / "Maps" / "Azeroth"
    directory = nested if nested.is_dir() else path
    return {entry.name.lower(): entry for entry in directory.iterdir() if entry.is_file()}


def chunks(data):
    offset = 0
    while offset < len(data):
        if len(data) - offset < 8:
            raise ValueError(f"truncated chunk header at {offset:#x}")
        tag, size = struct.unpack_from("<4sI", data, offset)
        tag = tag[::-1].decode("ascii")
        if not tag.isprintable():
            raise ValueError(f"invalid chunk tag at {offset:#x}")
        start = offset + 8
        offset = start + size
        if offset > len(data):
            raise ValueError(f"{tag} chunk at {start - 8:#x} exceeds its container")
        yield tag, data[start:offset]


def index_chunks(data, name):
    result = {}
    occurrences = Counter()
    for tag, payload in chunks(data):
        occurrences[tag] += 1
        label = f"{tag}[{occurrences[tag]}]"
        result[label] = payload
        if tag == "MCNK" and name.endswith(("_tex0.adt", "_obj0.adt")):
            sub_offset = 0
        elif tag == "MCNK" and name == ROOT:
            sub_offset = 128
            if len(payload) < sub_offset:
                raise ValueError(f"{label} lacks its 128-byte terrain header")
            result[f"{label}/HEADER[1]"] = payload[:sub_offset]
        else:
            continue
        sub_occurrences = Counter()
        for sub_tag, sub_payload in chunks(payload[sub_offset:]):
            sub_occurrences[sub_tag] += 1
            result[f"{label}/{sub_tag}[{sub_occurrences[sub_tag]}]"] = sub_payload
    if occurrences["MVER"] != 1 or result["MVER[1]"] != struct.pack("<I", 18):
        raise ValueError("expected a single MVER chunk with version 18")
    if name in (ROOT, "Azeroth_31_28_tex0.adt") and occurrences["MCNK"] != 256:
        raise ValueError(f"expected 256 MCNK chunks, found {occurrences['MCNK']}")
    return result


def tile_references(index):
    main = index.get("MAIN[1]", b"")
    if len(main) != 4096 * 8:
        raise ValueError("unexpected WDT MAIN size")
    main_flags, async_id = struct.unpack_from("<2I", main, TILE_INDEX * 8)
    maid = index.get("MAID[1]")
    if maid is None:
        references = "MAID absent"
    else:
        if len(maid) != 4096 * 32:
            raise ValueError("unexpected WDT MAID size")
        ids = struct.unpack_from("<8I", maid, TILE_INDEX * 32)
        references = "MAID " + ", ".join(str(item) for item in ids)
    mai2 = index.get("MAI2[1]")
    alternate = "MAI2 absent" if mai2 is None else f"MAI2 {len(mai2)} bytes"
    return f"MAIN flags={main_flags:#x}, asyncID={async_id}; {references}; {alternate}"


def describe_changes(original, saved):
    groups = defaultdict(list)
    for path in sorted(original.keys() | saved.keys()):
        before = original.get(path)
        after = saved.get(path)
        if before == after:
            continue
        tag = path.rsplit("/", 1)[-1].split("[", 1)[0]
        groups[tag].append((path, before, after))
    for tag, entries in sorted(groups.items()):
        path, before, after = entries[0]
        if tag in ROW_SIZES and before is not None and after is not None:
            row_size = ROW_SIZES[tag]
            if len(before) % row_size or len(after) % row_size:
                print(f"  {tag}: unrecognized placement record size")
            else:
                left = Counter(before[i:i + row_size] for i in range(0, len(before), row_size))
                right = Counter(after[i:i + row_size] for i in range(0, len(after), row_size))
                removed = sum((left - right).values())
                added = sum((right - left).values())
                print(f"  {tag}: {removed} removed/changed, {added} added/changed; compare ordering too")
        before_size = "absent" if before is None else f"{len(before)} B"
        after_size = "absent" if after is None else f"{len(after)} B"
        print(f"  {tag}: {len(entries)} changed chunk(s), first {path} ({before_size} -> {after_size})")
    if not groups:
        print("  Chunk payloads match by tag and occurrence. Inspect chunk order.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", type=Path, help="directory of original CASC exports")
    parser.add_argument("saved", type=Path, help="directory of resolved post-save assets")
    args = parser.parse_args()
    try:
        original = asset_directory(args.original)
        saved = asset_directory(args.saved)
    except OSError as error:
        parser.error(str(error))

    outcome = 0
    for name, file_id in FILES:
        print(f"{name} (Forever 1.60.1.71037 FileDataID {file_id})")
        key = name.lower()
        try:
            before = original[key].read_bytes()
            after = saved[key].read_bytes()
            print(f"  Original SHA256 {sha256(before).hexdigest()}")
            print(f"  Saved    SHA256 {sha256(after).hexdigest()}")
            original_chunks = index_chunks(before, name)
            saved_chunks = index_chunks(after, name)
            if name == "Azeroth.wdt":
                print(f"  Original tile 31,28: {tile_references(original_chunks)}")
                print(f"  Saved tile 31,28:    {tile_references(saved_chunks)}")
        except (KeyError, OSError, UnicodeError, ValueError) as error:
            print(f"  INCOMPLETE: {error}")
            outcome = 2
            continue
        if before == after:
            print("  BYTE IDENTICAL")
        else:
            print("  DIFFERENT: review before packaging")
            describe_changes(original_chunks, saved_chunks)
            outcome = max(outcome, 1)
    return outcome


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Read-only comparison of resolved Azeroth 31_28 assets before and after saving."""

import argparse
from collections import Counter, defaultdict
from dataclasses import dataclass
from hashlib import sha256
from pathlib import Path
import math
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
COLLISION_UID = 65746653
COLLISION_FDID = 1488891
USE_ALPHA = 0x100
COMPRESSED_ALPHA = 0x200


@dataclass(frozen=True)
class Chunk:
    tag: str
    offset: int
    payload: bytes


def asset_directory(path):
    nested = path / "World" / "Maps" / "Azeroth"
    directory = nested if nested.is_dir() else path
    return {entry.name.lower(): entry for entry in directory.iterdir() if entry.is_file()}


def chunks(data, offset=0):
    while offset < len(data):
        start = offset + 8
        if start > len(data):
            raise ValueError(f"truncated chunk header at {offset:#x}")
        tag, size = struct.unpack_from("<4sI", data, offset)
        if any(byte < 32 or byte > 126 for byte in tag):
            raise ValueError(f"invalid chunk tag at {offset:#x}")
        tag = tag[::-1].decode("ascii")
        if start + size > len(data):
            raise ValueError(f"{tag} chunk at {offset:#x} exceeds its container")
        yield Chunk(tag, offset, data[start:start + size])
        offset = start + size


def index_chunks(top, name):
    result = {}
    occurrences = Counter()
    for chunk in top:
        tag, payload = chunk.tag, chunk.payload
        occurrences[tag] += 1
        label = f"{tag}[{occurrences[tag]}]"
        result[label] = payload
        if tag != "MCNK":
            continue
        if name == ROOT:
            sub_offset = 128
            if len(payload) < sub_offset:
                raise ValueError(f"{label} lacks its 128-byte terrain header")
            result[f"{label}/HEADER[1]"] = payload[:sub_offset]
        elif name.endswith(("_tex0.adt", "_obj0.adt")):
            sub_offset = 0
        else:
            continue
        sub_occurrences = Counter()
        for sub in chunks(payload, sub_offset):
            sub_occurrences[sub.tag] += 1
            result[f"{label}/{sub.tag}[{sub_occurrences[sub.tag]}]"] = sub.payload
    if occurrences["MVER"] != 1 or result["MVER[1]"] != struct.pack("<I", 18):
        raise ValueError("expected a single MVER chunk with version 18")
    if name == ROOT or name.endswith(("_tex0.adt", "_obj0.adt")):
        if occurrences["MCNK"] != 256:
            raise ValueError(f"expected 256 MCNK chunks, found {occurrences['MCNK']}")
    return result


def u32s(data):
    return tuple(word for (word,) in struct.iter_unpack("<I", data))


def singleton(index, tag, size=None, optional=False):
    value = index.get(f"{tag}[1]")
    if value is None and optional:
        return None
    if value is None or f"{tag}[2]" in index or (size is not None and len(value) != size):
        raise ValueError(f"invalid or missing {tag} chunk")
    return value


def describe_wdt(before, after):
    def read(index):
        mphd = u32s(singleton(index, "MPHD", 32))
        data = singleton(index, "MAIN", 4096 * 8)
        main = tuple(struct.iter_unpack("<2I", data))
        maid = singleton(index, "MAID", 4096 * 32, optional=True)
        mai2 = singleton(index, "MAI2", 4096 * 32, optional=True)
        flags, async_id = main[TILE_INDEX]
        refs = "MAID absent" if maid is None else "MAID " + ", ".join(
            str(item) for item in struct.unpack_from("<8I", maid, TILE_INDEX * 32))
        alt = "MAI2 absent" if mai2 is None else "MAI2 " + ", ".join(
            str(item) for item in struct.unpack_from("<8I", mai2, TILE_INDEX * 32))
        return main, (maid, mai2), (f"MAIN flags={flags:#x}, asyncID={async_id}; {refs}; {alt}; "
                                    f"MPHD WDL FileDataID={mphd[6]}")

    left, left_tables, left_tile = read(before)
    right, right_tables, right_tile = read(after)
    print(f"  Original tile 31,28: {left_tile}")
    print(f"  Saved tile 31,28:    {right_tile}")
    topology = sum(bool(a[0] & 1) != bool(b[0] & 1) for a, b in zip(left, right))
    print(f"  MAIN topology: {topology} tile presence change(s)")
    for tag, a, b in zip(("MAID", "MAI2"), left_tables, right_tables):
        if a == b:
            print(f"  {tag} references: " + ("byte identical" if a is not None else "both absent"))
        elif a is not None and b is not None:
            count = sum(a[i:i + 32] != b[i:i + 32] for i in range(0, len(a), 32))
            print(f"  {tag} references: {count} tile row(s) changed")
        else:
            print(f"  {tag} references: missing in {'saved' if b is None else 'original'}")


def inspect_wdl(top, data_size):
    by_offset = {chunk.offset: chunk for chunk in top}
    issues = []
    tiles = {}
    indexed = set()
    table = [chunk.payload for chunk in top if chunk.tag == "MAOF"]
    if len(table) != 1 or len(table[0]) != 4096 * 4:
        return tiles, ["invalid or missing WDL MAOF table"]

    for index, offset in enumerate(u32s(table[0])):
        if not offset:
            continue
        entry = by_offset.get(offset)
        if entry is None or entry.tag != "MARE" or len(entry.payload) != 1090 or offset in indexed:
            issues.append(f"MAOF tile {index % 64},{index // 64} has invalid or shared MARE offset {offset:#x}")
            continue
        indexed.add(offset)
        parts = {"MARE": entry.payload}
        next_offset = offset + 8 + len(entry.payload)
        for tag in ("MAOE", "MAHO"):
            child = by_offset.get(next_offset)
            if child is None or child.tag != tag:
                continue
            if len(child.payload) != 32:
                issues.append(f"{tag} at {child.offset:#x} must contain 32 bytes")
            indexed.add(next_offset)
            parts[tag] = child.payload
            next_offset += 8 + len(child.payload)
        tiles[index] = parts
    orphaned = sum(chunk.tag in ("MARE", "MAOE", "MAHO") and chunk.offset not in indexed for chunk in top)
    if orphaned:
        issues.append(f"{orphaned} unindexed or misplaced MARE/MAOE/MAHO chunk(s)")
    complete_size = top[-1].offset + 8 + len(top[-1].payload) if top else 0
    if complete_size != data_size:
        issues.append(f"WDL final length {data_size:#x} does not match parsed end {complete_size:#x}")
    return tiles, issues


def describe_wdl(original, saved, original_tiles, saved_tiles):
    added = saved_tiles.keys() - original_tiles.keys()
    removed = original_tiles.keys() - saved_tiles.keys()
    shared = original_tiles.keys() & saved_tiles.keys()
    print(f"  MAOF: {len(original_tiles)} -> {len(saved_tiles)} valid indexed tiles, {len(added)} added, {len(removed)} removed")
    for tag in ("MARE", "MAOE", "MAHO"):
        changes = {i for i in shared if original_tiles[i].get(tag) != saved_tiles[i].get(tag)}
        lost = sum(tag in original_tiles[i] and tag not in saved_tiles[i] for i in shared)
        print(f"  {tag}: {len(changes)} changed shared tile(s), {len(changes - {TILE_INDEX})} outside 31,28, "
              f"{lost} lost record(s)")
    for tag in ("MLDD", "MLDX", "MLMD", "MLMX"):
        a, b = original.get(f"{tag}[1]"), saved.get(f"{tag}[1]")
        if a != b:
            print(f"  WDL native {tag}: {'lost' if b is None else 'changed'}")


def grid(index):
    parts = [{} for _ in range(256)]
    for path, data in index.items():
        if not path.startswith("MCNK[") or "/" not in path:
            continue
        chunk, name = path.split("/", 1)
        position = int(chunk[5:-1]) - 1
        tag = name.split("[", 1)[0]
        if tag in parts[position]:
            raise ValueError(f"{chunk} contains duplicate {tag} subchunks")
        parts[position][tag] = data
    return parts


def root_metrics(top):
    metrics = {}
    defects = Counter()
    mcnks = (chunk for chunk in top if chunk.tag == "MCNK")
    for chunk in mcnks:
        header = chunk.payload[:128]
        flags, x, y = struct.unpack_from("<3I", header)
        if x >= 16 or y >= 16 or (x, y) in metrics:
            raise ValueError(f"invalid or duplicate ROOT MCNK position {x},{y}")
        parts = {}
        for sub in chunks(chunk.payload, 128):
            if sub.tag in parts and sub.tag in {"MCVT", "MCNR", "MCCV", "MCSE", "MCSH", "MCLV"}:
                raise ValueError(f"ROOT MCNK {x},{y} contains duplicate {sub.tag} subchunks")
            parts[sub.tag] = sub
        color = parts.get("MCCV")
        normal = parts.get("MCNR")
        if "MCVT" not in parts or len(parts["MCVT"].payload) != 580:
            defects["MCVT does not contain 145 heights"] += 1
        if color and len(color.payload) != 580:
            defects["MCCV does not contain 145 four-byte colors"] += 1
        if normal is None or len(normal.payload) != 448:
            defects["MCNR lacks its native 13-byte tail or normal data"] += 1
        offsets = [("MCSH", 44), ("MCSE", 88), ("MCCV", 116), ("MCLV", 120)]
        if not flags & 0x10000:
            offsets += [("MCVT", 20), ("MCNR", 24)]
        for tag, offset in offsets:
            actual = struct.unpack_from("<I", header, offset)[0]
            sub = parts.get(tag)
            expected = sub.offset + 8 if sub else 0
            if actual != expected and (actual or sub and sub.payload):
                defects[f"{tag} MCNK header offset does not resolve to its subchunk"] += 1
        sound = parts.get("MCSE")
        expected_count = struct.unpack_from("<I", header, 92)[0]
        if len(sound.payload if sound else b"") != expected_count * 28:
            defects["MCSE emitter count does not match its payload"] += 1
        metrics[x, y] = (normal.payload if normal else b"", color.payload if color else b"", header[64:80], header[80:88])
    return metrics, [f"{description} ({count} MCNKs)" for description, count in sorted(defects.items())]


def differing_cells(before, after, bits):
    mask = (1 << bits) - 1
    return sum(bool((a ^ b) & (mask << shift)) for a, b in zip(before, after)
               for shift in range(0, 8, bits))


def describe_root(before, after):
    pairs = [(before[key], after[key]) for key in before.keys() & after.keys()]
    print(f"  MCNR: {sum(a[0][:435] != b[0][:435] for a, b in pairs)} normal vector payload(s) changed; "
          f"{sum(a[0][435:] != b[0][435:] for a, b in pairs)} tail(s) changed")
    rgba = sum(a[1] != b[1] for a, b in pairs)
    fourth = sum(a[1][3::4] != b[1][3::4] for a, b in pairs)
    print(f"  MCCV: {rgba} RGBA payload(s) changed; {fourth} MCNK(s) with a changed fourth channel")
    selectors = sum(differing_cells(a[2], b[2], 2) for a, b in pairs)
    stencil = sum(differing_cells(a[3], b[3], 1) for a, b in pairs)
    print(f"  Ground-effect selector: {selectors} two-bit cell(s) changed; stencil: {stencil} bit(s) changed")


def decode_alpha(payload, compressed):
    if not compressed:
        if len(payload) != 4096:
            raise ValueError(f"raw MCAL layer has {len(payload)} bytes instead of 4096")
        return payload

    decoded = bytearray()
    offset = 0
    while offset < len(payload):
        control = payload[offset]
        offset += 1
        count = control & 0x7f
        fill = bool(control & 0x80)
        end = offset + (1 if fill else count)
        if not count or end > len(payload) or len(decoded) + count > 4096:
            raise ValueError("invalid compressed MCAL run")
        decoded.extend(payload[offset:end] * (count if fill else 1))
        offset = end
    if len(decoded) != 4096:
        raise ValueError(f"compressed MCAL layer expands to {len(decoded)} bytes instead of 4096")
    return bytes(decoded)


def texture_layers(index):
    texture_ids = u32s(singleton(index, "MDID"))
    height_data = singleton(index, "MHID", optional=True)
    heights = u32s(height_data) if height_data is not None else (None,) * len(texture_ids)
    if len(texture_ids) != len(heights):
        raise ValueError("MHID texture count does not match MDID")
    result = []
    for position, parts in enumerate(grid(index), 1):
        try:
            layers = list(struct.iter_unpack("<4I", parts["MCLY"]))
            alpha = parts.get("MCAL", b"")
            offsets = [start for i, (_, flags, start, _) in enumerate(layers) if i and flags & USE_ALPHA]
            if (offsets and (offsets[0] != 0 or offsets[-1] >= len(alpha))
                    or offsets != sorted(set(offsets)) or (not offsets and alpha)):
                raise ValueError("MCAL alpha offsets do not partition its payload")
            raw_layers = []
            alpha_offsets = iter([*offsets[1:], len(alpha)])
            for i, (slot, flags, start, effect) in enumerate(layers):
                if slot >= len(texture_ids):
                    raise ValueError(f"MCLY references texture slot {slot} outside MDID")
                content = decode_alpha(alpha[start:next(alpha_offsets)], flags & COMPRESSED_ALPHA) if i and flags & USE_ALPHA else None
                raw_layers.append(((texture_ids[slot], heights[slot], flags & ~COMPRESSED_ALPHA, effect), content))
            result.append(raw_layers)
        except (KeyError, struct.error, ValueError) as error:
            raise ValueError(f"TEX0 MCNK[{position}]: {error}") from error
    return result


def describe_texture(before, after):
    matching = [(a, b) for ac, bc in zip(before, after) for a, b in zip(ac, bc)]
    layer_changes = sum(abs(len(a) - len(b)) for a, b in zip(before, after))
    metadata = sum(a[0] != b[0] for a, b in matching)
    identical = sum(a[1] == b[1] and a[1] is not None for a, b in matching)
    changed = sum(a[1] != b[1] for a, b in matching)
    print(f"  MCLY: {metadata} matched layer metadata change(s), {layer_changes} unmatched layer(s)")
    print(f"  Decoded MCAL: {identical} identical alpha layer(s), {changed} changed alpha layer(s) among corresponding layers")


def placement_rows(index, tag):
    data = singleton(index, tag, optional=True) or b""
    stride = ROW_SIZES[tag]
    if len(data) % stride:
        raise ValueError(f"{tag} has an invalid placement record size")
    rows = {}
    for start in range(0, len(data), stride):
        record = data[start:start + stride]
        file_id, uid = struct.unpack_from("<2I", record)
        if uid in rows:
            raise ValueError(f"{tag} has a duplicate placement UID {uid}")
        if not all(math.isfinite(value) for value in struct.unpack_from("<6f", record, 8)):
            raise ValueError(f"{tag} UID {uid} has a non-finite transform")
        rows[uid] = (file_id, record)
    return rows


def primary_references(index, placements):
    refs = defaultdict(set)
    for i, parts in enumerate(grid(index)):
        for tag, ref_tag in (("MDDF", "MCRD"), ("MODF", "MCRW")):
            order = tuple(placements[tag])
            indices = u32s(parts.get(ref_tag, b""))
            if len(indices) != len(set(indices)) or any(row >= len(order) for row in indices):
                raise ValueError(f"OBJ0 MCNK[{i + 1}] has duplicate or out-of-range {ref_tag} row")
            for row in indices:
                refs[tag, order[row]].add((i % 16, i // 16))
    return refs


def lod_extents(index, placements):
    extents = {}
    ranges = defaultdict(set)
    for tag, bounds_tag in (("MLDD", "MLDX"), ("MLMD", "MLMX")):
        rows = placements[tag]
        data = singleton(index, bounds_tag, len(rows) * 28, optional=not rows) or b""
        for i, uid in enumerate(rows):
            extents[tag, uid] = data[i * 28:(i + 1) * 28]
    levels = singleton(index, "MLFD", 48, optional=True)
    if levels is not None:
        words = u32s(levels)
        for kind, tag in enumerate(("MLDD", "MLMD")):
            first = kind * 6
            order = tuple(placements[tag])
            for i in range(first, first + 3):
                start = words[i]
                end = start + words[i + 3]
                if end > len(order):
                    raise ValueError(f"MLFD range extends beyond {tag}")
                for uid in order[start:end]:
                    ranges[tag, uid].add(i - first)
    return extents, ranges


def same_placement(before, after, tag):
    suffix = 56 if tag == "MODF" else 32  # MODF's embedded bounds have a separate comparison.
    return (before[:20] == after[:20] and before[suffix:] == after[suffix:]
            and all(abs(math.remainder(a - b, 360)) <= 0.0001
                    for a, b in zip(struct.unpack_from("<3f", before, 20), struct.unpack_from("<3f", after, 20))))


def describe_objects(before, after, lod):
    tags = ("MLDD", "MLMD") if lod else ("MDDF", "MODF")
    original = {tag: placement_rows(before, tag) for tag in tags}
    saved = {tag: placement_rows(after, tag) for tag in tags}
    if lod:
        left, old_ranges = lod_extents(before, original)
        right, new_ranges = lod_extents(after, saved)
    else:
        left = primary_references(before, original)
        right = primary_references(after, saved)
    for tag in tags:
        added = saved[tag].keys() - original[tag].keys()
        removed = original[tag].keys() - saved[tag].keys()
        shared = original[tag].keys() & saved[tag].keys()
        unchanged = {uid for uid in shared if same_placement(original[tag][uid][1], saved[tag][uid][1], tag)}
        equivalent = sum(original[tag][uid][1][20:32] != saved[tag][uid][1][20:32] for uid in unchanged)
        print(f"  {tag} by UID: {len(added)} added, {len(removed)} removed, {len(shared - unchanged)} edited, "
              f"{equivalent} equivalent rotation encoding(s)")
        modified = {uid for uid in unchanged if left.get((tag, uid)) != right.get((tag, uid))}
        print(f"  {tag} unchanged UIDs: {len(modified)} with changed {'LOD extents' if lod else 'chunk memberships'}")
        if lod:
            changed_ranges = sum(old_ranges.get((tag, uid)) != new_ranges.get((tag, uid)) for uid in unchanged)
            print(f"  {tag} unchanged UIDs: {changed_ranges} with changed MLFD LOD membership")
        if tag == "MODF":
            changed_bounds = sum(original[tag][uid][1][32:56] != saved[tag][uid][1][32:56] for uid in shared)
            print(f"  MODF: {changed_bounds} shared UID(s) with changed embedded bounds")
        if not lod and tag == "MDDF" and original[tag].get(COLLISION_UID, (None,))[0] == COLLISION_FDID:
            before_refs = left.get((tag, COLLISION_UID), set())
            after_refs = right.get((tag, COLLISION_UID), set())
            missing = sorted(before_refs - after_refs)
            print(f"  Collision-only M2 UID {COLLISION_UID}, FileDataID {COLLISION_FDID}: "
                  f"{len(before_refs)} -> {len(after_refs)} chunk reference(s)"
                  + (f"; missing original chunks {missing}" if missing else ""))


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
            stride = ROW_SIZES[tag]
            if len(before) % stride or len(after) % stride:
                print(f"  {tag}: unrecognized placement record size")
            else:
                left = Counter(before[i:i + stride] for i in range(0, len(before), stride))
                right = Counter(after[i:i + stride] for i in range(0, len(after), stride))
                print(f"  {tag}: {sum((left - right).values())} removed/changed, "
                      f"{sum((right - left).values())} added/changed; compare ordering too")
        before_size = "absent" if before is None else f"{len(before)} B"
        after_size = "absent" if after is None else f"{len(after)} B"
        print(f"  {tag}: {len(entries)} changed chunk(s), first {path} ({before_size} -> {after_size})")
    if not groups:
        print("  Chunk payloads match by tag and occurrence. Inspect chunk order.")


def compare_asset(before, after, name):
    issues = []
    tops, indexes = [], []
    for side, data in (("original", before), ("saved", after)):
        top = []
        try:
            top.extend(chunks(data))
        except ValueError as error:
            if name != "Azeroth.wdl" or not top:
                raise
            issues.append(f"{side} {error}")
        tops.append(top)
        indexes.append(index_chunks(top, name))
    left, right = indexes

    if name == "Azeroth.wdt":
        describe_wdt(left, right)
    elif name == "Azeroth.wdl":
        original_tiles, old_issues = inspect_wdl(tops[0], len(before))
        saved_tiles, new_issues = inspect_wdl(tops[1], len(after))
        describe_wdl(left, right, original_tiles, saved_tiles)
        issues.extend(f"{side} {issue}" for side, errors in (("original", old_issues), ("saved", new_issues))
                      for issue in errors)
    elif name == ROOT:
        original_metrics, old_issues = root_metrics(tops[0])
        saved_metrics, new_issues = root_metrics(tops[1])
        describe_root(original_metrics, saved_metrics)
        issues.extend(f"{side} {issue}" for side, errors in (("original", old_issues), ("saved", new_issues))
                      for issue in errors)
    elif name.endswith("_tex0.adt"):
        describe_texture(texture_layers(left), texture_layers(right))
    elif name.endswith(("_obj0.adt", "_obj1.adt")):
        describe_objects(left, right, name.endswith("_obj1.adt"))

    if issues:
        for issue in issues[:10]:
            print(f"  Structural defect: {issue}")
        if len(issues) > 10:
            print(f"  {len(issues) - 10} additional structural defect(s)")
        print("  INCOMPLETE: structural checks failed")
    if before == after and not issues:
        print("  BYTE IDENTICAL")
        return 0
    if before != after:
        print("  DIFFERENT: review before packaging")
        describe_changes(left, right)
    return 2 if issues else 1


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
            outcome = max(outcome, compare_asset(before, after, name))
        except (KeyError, OSError, UnicodeError, ValueError, struct.error) as error:
            print(f"  INCOMPLETE: {error}")
            outcome = 2
    return outcome


if __name__ == "__main__":
    raise SystemExit(main())

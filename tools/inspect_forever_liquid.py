#!/usr/bin/env python3
"""Authenticate and compare native Forever liquid data, or emit research sidecars."""

import argparse
import hashlib
import json
from pathlib import Path
from struct import unpack_from

from forever_liquid_reference import coverage, depth, edits, patches, seams, shoreline, surfaces
from forever_liquid_reference.formats import FormatError, OBJECT_FORMATS, chunk_map, decode_tile, read_chunks

DEFAULT_MANIFEST = Path(__file__).resolve().parents[1] / "tests/fixtures/forever-liquid-reference-71037.json"
BUILD = "1.60.1.71037"
PROFILES = {"analyze": "analysis", "generate": "generation"}


def coordinates(text):
    try:
        x, y = (int(value) for value in text.split(","))
        if 0 <= x < 64 and 0 <= y < 64:
            return x, y
    except ValueError:
        pass
    raise argparse.ArgumentTypeError("expected ADT coordinates X,Y in the 0–63 grid")


def read_asset(assets, record):
    name = record["file"]
    if not name or name != Path(name).name or "/" in name or "\\" in name or name in (".", ".."):
        raise FormatError(f"invalid asset filename {name!r} in manifest")
    source = assets / name
    data = source.read_bytes()
    if hashlib.sha256(data).hexdigest() != record["sha256"]:
        raise FormatError(f"SHA-256 mismatch for {source}")
    if "size" in record and len(data) != record["size"]:
        raise FormatError(f"CASC decompressed size mismatch for {source}")
    if ("cascContentKey" in record
            and hashlib.md5(data, usedforsecurity=False).hexdigest() != record["cascContentKey"]):
        raise FormatError(f"CASC content key mismatch for {source}")
    return data


def read_wdt(assets, manifest):
    """Authenticate the WDT and require both complete tile tables."""
    wdt = chunk_map(read_chunks(read_asset(assets, manifest["wdt"])))
    if len(wdt.get("MAIN", b"")) != 64 * 64 * 8 or len(wdt.get("MAID", b"")) != 64 * 64 * 32:
        raise FormatError("the WDT requires complete MAIN and MAID tables")
    return wdt


def wdt_present_tiles(wdt):
    """Return every authored ADT in the WDT, including tiles outside the corpus."""
    return frozenset((i % 64, i // 64) for i in range(64 * 64)
                     if unpack_from("<I", wdt["MAIN"], i * 8)[0] & 1)


def manifest_liquid_layouts(manifest):
    layouts = {}
    for row in manifest.get("liquidLayouts", []):
        type_id = row["typeId"]
        selector = row["selector"]
        material = row["materialId"]
        layout = row["vertexFormat"]
        key = type_id, selector
        if (any(type(value) is not int for value in (type_id, selector, material, layout))
                or not 1 <= type_id <= 65535 or not 6 <= selector <= 65535
                or material <= 0 or not 0 <= layout <= 5 or key in layouts or key in OBJECT_FORMATS):
            raise FormatError(f"invalid or duplicate manifest LiquidObject layout {row!r}")
        layouts[key] = layout
    return layouts


def load_corpus(assets, manifest_path):
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if (manifest.get("formatVersion"), manifest.get("product"), manifest.get("build")) != (1, "wowf", BUILD):
        raise FormatError("expected a version 1 wowf manifest for 1.60.1.71037")
    wdt = read_wdt(assets, manifest)
    present_tiles = wdt_present_tiles(wdt)
    layouts = manifest_liquid_layouts(manifest)
    tiles, sources = {}, {}
    for entry in manifest["tiles"]:
        x, y = entry["x"], entry["y"]
        key = x, y
        if not (0 <= x < 64 and 0 <= y < 64) or key in sources:
            raise FormatError(f"invalid or duplicate manifest tile {x},{y}")
        tile_index = y * 64 + x
        if key not in present_tiles:
            raise FormatError(f"WDT marks tile {x},{y} absent")
        ids = unpack_from("<8I", wdt["MAID"], tile_index * 32)
        if not ids[0] or not ids[4] or (ids[0], ids[4]) != (entry["root"]["fileDataID"], entry["lod"]["fileDataID"]):
            raise FormatError(f"WDT MAID FileDataIDs differ for tile {x},{y}")
        root = read_asset(assets, entry["root"])
        lod = read_asset(assets, entry["lod"])
        try:
            tiles[key] = decode_tile(x, y, root, lod, liquid_formats=layouts)
        except FormatError as error:
            raise FormatError(f"tile {x},{y}: {error}") from error
        sources[key] = entry
    if not tiles:
        raise FormatError("the manifest has no tiles")
    return manifest, sources, tiles


def report_for(args):
    manifest, sources, tiles = load_corpus(args.assets, args.manifest)
    analyze = args.command == "analyze"
    edit_path = getattr(args, "edits", None)
    authored = not analyze and (getattr(args, "authored", False) or edit_path is not None)
    edited = set()
    if edit_path is not None:
        spec = json.loads(edit_path.read_text(encoding="utf-8"))
        pending = edits.apply_edits(tiles, spec, expected_tiles=wdt_present_tiles(read_wdt(args.assets, manifest)))
        edited = {key for key in tiles if pending[key] is not tiles[key]}
        tiles = pending
    selected = set(args.tile) if args.tile else edited or set(tiles)
    missing = selected - tiles.keys()
    if missing:
        raise FormatError(f"selected coordinates absent from the manifest: {sorted(missing)}")
    result = {"formatVersion": 1, "mode": PROFILES[args.command], "product": "wowf",
              "build": BUILD, "map": manifest["map"], "authenticated_source_tiles": len(tiles), "tiles": []}
    if authored:
        result["input"] = "authored_root_terrain_and_layers"
        result["edited_tiles"] = sorted(edited)
    modules = {"depth": depth, "shoreline": shoreline, "surface": surfaces, "patches": patches}
    for x, y in sorted(selected):
        tile = tiles[x, y]
        source = sources[x, y]
        entry = {"x": x, "y": y, "kinds": source["kinds"], "root": source["root"], "lod": source["lod"],
                 "active_cells": len(tile.cells), "layer_records": len(tile.layers),
                 "legacy_mesh_records": len(tile.legacy_mesh),
                 "unknown_vertex_layouts": sum(layer.heights is None for layer in tile.layers)}
        if authored:
            entry.update(edits.generate_authored(tile, tiles))
        else:
            for name, module in modules.items():
                entry[name] = module.analyze(tile, tiles) if analyze else module.generate(tile, tiles)
        if analyze and args.terrain_lod:
            entry["terrain_lod"] = coverage.analyze(tile)
        result["tiles"].append(entry)
    if analyze:
        result["seams"] = seams.analyze(tiles, selected)
    else:
        result["publication"] = "research-sidecar-only"
        result["seams"] = seams.compare_candidates(result["tiles"])
    return result


def summary(result):
    tiles = result["tiles"]
    print(f"{result['build']} {result['product']} {result['map']}: "
          f"{len(tiles)}/{result['authenticated_source_tiles']} authenticated tiles selected.")
    if result["mode"] == "analysis":
        for tile in tiles:
            print(f"  {tile['x']:2},{tile['y']:2}   {tile['active_cells']:5} active cells"
                  f"   MLLD {tile['depth']['status']}   {len(tile['kinds'])} fixture tags")
        print(f"{len(result['seams'])} cardinal or diagonal comparisons.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="command", required=True)
    for command in PROFILES:
        tool = modes.add_parser(command)
        tool.add_argument("--assets", type=Path, required=True, help="directory with original WDT, ROOT and LOD files")
        tool.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
        tool.add_argument("--tile", type=coordinates, action="append", help="select X,Y; can be repeated")
        if command == "analyze":
            tool.add_argument("--json", type=Path, dest="output", help="write the detailed report to a new file")
            tool.add_argument("--terrain-lod", action="store_true", help="include projected native LOD coverage analysis")
        else:
            tool.add_argument("--output", type=Path, required=True, help="new JSON sidecar for research only")
            tool.add_argument("--authored", action="store_true", help="derive candidates without native derived input")
            tool.add_argument("--edits", type=Path, help="apply an authored terrain and liquid edit JSON in memory")
    args = parser.parse_args()
    try:
        result = report_for(args)
        if args.output is not None:
            with args.output.open("x", encoding="utf-8") as output:
                json.dump(result, output, indent=2, allow_nan=False)
                output.write("\n")
            print(f"Wrote {args.output}")
        summary(result)
    except (OSError, ValueError, KeyError, TypeError, OverflowError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
# This file is part of Noggit3, licensed under GNU General Public License (version 3).
"""Validate the pinned 71037 shoreline edit and optionally emit its lab ADTs."""

import argparse
from collections import Counter
from fractions import Fraction
from hashlib import sha256
import json
from math import floor, sqrt
from pathlib import Path
from struct import pack, pack_into, unpack_from
import subprocess
import tempfile

from forever_liquid_reference import coverage, edits, seams, shoreline, shoreline_experiment
from forever_liquid_reference.formats import FormatError, chunk_map, decode_tile, read_chunks
from inspect_forever_liquid import BUILD, load_corpus, read_asset, read_wdt, wdt_present_tiles

MANIFEST = Path(__file__).resolve().parents[1] / "tests/fixtures/forever-shoreline-experiment-71037.json"
TILE = (31, 26)
POINT = (29, 45)
CHUNK = (1, 2)
ROOT_SAMPLE = 117
LOD_SAMPLE = 19471
HEIGHT = 0.25


def require(condition, message):
    if not condition:
        raise FormatError(message)


def encode_chunks(parts):
    return b"".join(tag.encode("ascii")[::-1] + pack("<I", len(payload)) + payload for tag, payload in parts)


def digest(data):
    return {"size": len(data), "sha256": sha256(data).hexdigest()}


def compare_chunks(before, after):
    """Keep repeated chunk occurrences and compare their actual payloads."""
    old, new = read_chunks(before), read_chunks(after)
    require([tag for tag, _ in old] == [tag for tag, _ in new], "Native chunk order or inventory changed")
    seen = Counter()
    changes = []
    for (tag, original), (_, candidate) in zip(old, new, strict=True):
        ordinal = seen[tag]
        seen[tag] += 1
        if original != candidate:
            changes.append({"tag": tag, "ordinal": ordinal, "before": digest(original), "after": digest(candidate)})
    return {"before": digest(before), "after": digest(after), "chunk_count": len(old),
            "unchanged_chunks": len(old) - len(changes), "changed_chunks": changes}


def verify_inputs(assets):
    manifest, sources, tiles = load_corpus(assets, MANIFEST)
    neighborhood = {(x, y) for x in range(30, 33) for y in range(25, 28)}
    require(tiles.keys() == neighborhood, "Expected all nine stock neighborhood tiles")
    wdt = read_wdt(assets, manifest)
    index = TILE[1] * 64 + TILE[0]
    maid = unpack_from("<8I", wdt["MAID"], 32 * index)
    expected = {"obj0": maid[1], "obj1": maid[2], "tex0": maid[3], "occ": unpack_from("<I", wdt["MPHD"], 8)[0]}
    companions = manifest["companions"]
    require(companions.keys() == expected.keys() | {"wdl"}, "Experiment companion manifest is incomplete")
    for role, fdid in expected.items():
        require(companions[role]["fileDataID"] == fdid != 0, f"WDT reference differs for {role}")
    return manifest, sources, tiles, wdt_present_tiles(wdt), {role: read_asset(assets, record)
                                                             for role, record in companions.items()}


def root_sample(x, y):
    """Address the half-cell lattice within the selected MCNK."""
    x, y = x - 16 * CHUNK[0], y - 16 * CHUNK[1]
    require(x % 2 == y % 2 and 0 <= x < 16 and 0 <= y < 16, "Normal halo leaves the experiment chunk")
    return (y // 2) * 17 + x // 2 + 9 * (y % 2)


def normal_bytes(heights, x, y):
    scale = 25 / 12  # Half of a 128th of a 1600/3-yard ADT.
    origin = heights[root_sample(x, y)]
    fan = [(dx * scale, heights[root_sample(x + dx, y + dy)] - origin, dy * scale)
           for dx, dy in ((1, -1), (-1, -1), (-1, 1), (1, 1))]
    summed = [0.0, 0.0, 0.0]
    for left, right in zip(fan, fan[1:] + fan[:1], strict=True):
        for i in range(3):
            j, k = (i + 1) % 3, (i + 2) % 3
            summed[i] += left[j] * right[k] - left[k] * right[j]
    length = sqrt(sum(component * component for component in summed))
    nx, ny, nz = (floor(component * 127 / length) for component in summed)
    return pack("<3b", -nz, -nx, ny)


def edit_root(stock, edit):
    """Change exactly one MCVT word and the five normals affected by its fan."""
    parts = read_chunks(stock)
    x, y = POINT
    halo = ((x, y), (x - 1, y - 1), (x + 1, y - 1), (x - 1, y + 1), (x + 1, y + 1))
    changes = []
    for position, (tag, payload) in enumerate(parts):
        if tag != "MCNK" or unpack_from("<2I", payload, 4) != CHUNK:
            continue
        subchunks = read_chunks(payload[128:])
        indexed = chunk_map(subchunks)
        mcvt, mcnr = indexed["MCVT"], indexed["MCNR"]
        require(len(mcvt) == 145 * 4 and len(mcnr) in (435, 448), "Unexpected MCVT or MCNR length")
        wire = edit["native_encoding"]
        require(unpack_from("<I", mcvt, ROOT_SAMPLE * 4)[0] == wire["old_relative_word"], "Stock MCVT word differs")
        heights, normals = bytearray(mcvt), bytearray(mcnr)
        pack_into("<I", heights, ROOT_SAMPLE * 4, wire["proposed_relative_word"])
        base = unpack_from("<f", payload, 112)[0]
        absolute = [unpack_from("<f", pack("<f", base + relative))[0]
                    for relative in unpack_from("<145f", heights)]
        for p in halo:
            index = root_sample(*p)
            i = index * 3
            normal = normal_bytes(absolute, *p)
            if normal != normals[i:i + 3]:
                changes.append({"half_cell": p, "index": index, "old_hex": normals[i:i + 3].hex(), "new_hex": normal.hex()})
            normals[i:i + 3] = normal
        replacements = {"MCVT": bytes(heights), "MCNR": bytes(normals)}
        changed = encode_chunks((name, replacements.get(name, data)) for name, data in subchunks)
        require(len(payload) == 128 + len(changed), "Terrain experiment changed MCNK size or offsets")
        parts[position] = tag, payload[:128] + changed
        sections = compare_chunks(payload[128:], changed)
        return encode_chunks(parts), changes, sections
    raise FormatError("Could not find controlled MCNK")


def audit_experiment(tiles, present):
    target = tiles[TILE]
    x, y = POINT
    edited = edits.apply_edits(tiles, {"formatVersion": 1, "terrain": [{"tile": list(TILE), "x": x, "y": y,
                                                                      "height": HEIGHT}]}, expected_tiles=present)
    audit = shoreline_experiment.audit_liquid(target, edited[TILE], tiles, edited)
    only_edit, = audit["terrain_changes"]
    require(only_edit["root_half_grid"] == POINT and only_edit["vertex"] == ROOT_SAMPLE
            and only_edit["native_encoding"]["proposed_word_is_exact"], "Terrain edit does not match the pinned case")
    windows = audit["masd_windows"]
    require(not audit["missing_window_owners"] and len(windows) == 9, "Missing neighboring MASD inputs")
    main = next(window for window in windows if window["tile"] == TILE)
    require(main["stock_depth_matches"] == 132 ** 2 and main["stock_seeds_match_original_candidate"]
            and main["added_seeds"] == [(16, 24)], "The affected window failed the stock or new seed control")
    all_depth_changes = [change for window in windows for change in window["changed_depth_samples"]]
    require(all_depth_changes == main["changed_depth_samples"] and len(all_depth_changes) == 1,
            "Expected one MASD depth change in the target window only")
    change = all_depth_changes[0]
    require(change["raster"] == (16, 24) and change["old_mcvtrange"]["unique_binary16_word"] == change["old_depth_word"]
            and change["new_mcvtrange"]["unique_binary16_word"] == change["new_depth_word"],
            "The affected MASD depth word is ambiguous")
    require(all(not window["wet_sign_changes"] and not window["removed_seeds"]
                and window["changed_dense_surface_candidate_words"] == 0 and
                (window["tile"] == TILE or not window["added_seeds"]) for window in windows),
            "The edit changes authored surface input, wet signs, or a neighboring seed")
    dependencies = audit["liquid_dependencies"]
    require(all(dependencies[key] for key in ("authored_geometry_unchanged", "mh2o_vertex_depth_candidates_equal_stock",
                "mh2o_attribute_candidates_equal_stock", "mlld_candidates_equal_stock", "malp_candidate_unchanged"))
            and dependencies["malp_archive_replay_status"] == "authored_topology_and_tessellation_reused",
            "The edit cannot keep stock MH2O, MLLD or MALP")
    propagation = shoreline.compare_edit(target, edited[TILE], tiles, edited)
    require(propagation["status"] == "consensus_candidate" and not propagation["shared_apron_change_count"],
            f"The edited MASD has no isolated propagation consensus ({propagation['status']})")
    audit["native_exact"] = False
    audit["propagation"] = propagation
    audit["affected_masd_windows"] = [TILE]
    return edited[TILE], audit


def patch_masd(stock, audit):
    candidate = bytearray(stock)
    seed_depth, = next(window["changed_depth_samples"] for window in audit["masd_windows"] if window["tile"] == TILE)
    for row in audit["propagation"]["changes"]:
        at = row["index"] * 8
        require(unpack_from("<2H", stock, at) == (row["old_distance"], row["old_direction"]),
                "Propagated MASD does not match stock at the edited sample")
        pack_into("<2H", candidate, at, row["new_distance"], row["new_direction"])
    x, y = seed_depth["raster"]
    at = (y * 132 + x) * 8 + 4
    require(unpack_from("<H", stock, at)[0] == seed_depth["old_depth_word"], "Stock MASD depth word differs")
    pack_into("<H", candidate, at, seed_depth["new_depth_word"])
    changes = [sum(stock[i:i + 2] != candidate[i:i + 2] for i in range(channel, len(stock), 8))
               for channel in range(0, 8, 2)]
    counts = dict(zip(("distance", "direction", "depth", "surface"), changes, strict=True))
    want = {"distance": sum(row["old_distance"] != row["new_distance"] for row in audit["propagation"]["changes"]),
            "direction": sum(row["old_direction"] != row["new_direction"] for row in audit["propagation"]["changes"]),
            "depth": 1, "surface": 0}
    require(counts == want, "MASD byte changes differ from the audited sparse delta")
    return bytes(candidate), {"changed_words": counts, "changed_bytes": sum(a != b for a, b in zip(stock, candidate)),
                              "before": digest(stock), "after": digest(candidate)}


def verify_masd_aprons(tiles, edited):
    stock = tiles[TILE].lod_chunks["MASD"]
    comparisons = []
    for key, neighbor in sorted(tiles.items()):
        if key == TILE:
            continue
        apron = neighbor.lod_chunks["MASD"]
        count = 0
        stock_agreement = dict.fromkeys(seams.CHANNELS, 0)
        for _, _, i, j in seams._overlap_indexes(TILE, key):
            words = unpack_from("<4H", stock, i * 8)
            require(words == unpack_from("<4H", edited, i * 8), f"The overlay changed the MASD apron at {key}")
            for channel, a, b in zip(seams.CHANNELS, words, unpack_from("<4H", apron, j * 8), strict=True):
                stock_agreement[channel] += a == b
            count += 1
        comparisons.append({"tile": key, "overlap_samples": count, "stock_matching_words": stock_agreement,
                            "candidate_changed_target_words": 0})
    return comparisons


def rotated(face):
    start = face.index(min(face))
    return face[start:] + face[:start]


def patch_boundary(faces):
    edges = Counter()
    for a, b, c in faces:
        for start, end in ((a, b), (b, c), (c, a)):
            edge = tuple(sorted((start, end)))
            edges[edge] += 1 if start < end else -1
    return {edge: count for edge, count in edges.items() if count}


def project(faces, points, heights, point):
    estimates = set()
    for face in faces:
        a, b, c = (points[index] for index in face)
        area = coverage._cross(a, b, c)
        weights = (coverage._cross(b, c, point), coverage._cross(c, a, point), coverage._cross(a, b, point))
        if all(weight <= 0 for weight in weights):
            estimates.add(sum(heights[index] * Fraction(weight, area) for index, weight in zip(face, weights)))
    require(len(estimates) <= 1, f"Conflicting native LOD heights at {point}")
    return next(iter(estimates), None)


def clip_polygon(polygon, axis, cutoff, sign):
    result = []
    for start, end in zip(polygon, polygon[1:] + polygon[:1], strict=True):
        a, b = ((point[axis] - cutoff) * sign for point in (start, end))
        if a >= 0:
            result.append(start)
        if (a >= 0) != (b >= 0):
            result.append(tuple(left + (right - left) * a / (a - b) for left, right in zip(start, end, strict=True)))
    return result


def exposed_ocean_area(triangles, tile):
    """Measure projected terrain strictly above the authenticated flat-ocean cells."""
    area = Fraction(0)
    for triangle in triangles:
        xs, ys, _ = zip(*triangle)
        for y in range(int(min(ys)) // 2, (int(max(ys)) + 1) // 2):
            for x in range(int(min(xs)) // 2, (int(max(xs)) + 1) // 2):
                layers = tile.cells.get((x, y))
                if not layers:
                    continue
                polygon = list(triangle)
                for axis, bound, direction in ((0, 2 * x, 1), (0, 2 * x + 2, -1), (1, 2 * y, 1), (1, 2 * y + 2, -1)):
                    polygon = clip_polygon(polygon, axis, bound, direction)
                if not polygon or max(point[2] for point in polygon) <= 0:
                    continue
                require(len(layers) == 1 and (layers[0].type_id, layers[0].selector, layers[0].heights) == (1250, 42, (0,) * 4),
                        "The changed mesh overlaps unverified non-flat-ocean geometry")
                polygon = clip_polygon(polygon, 2, 0, 1)
                area += abs(sum(a[0] * b[1] - b[0] * a[1]
                                for a, b in zip(polygon, polygon[1:] + polygon[:1], strict=True))) / 2
    return float(area * Fraction(25, 12) ** 2)


def root_exposure(before, after):
    x, y = POINT
    cell = x // 2, y // 2
    corners = [(x - 1, y - 1), (x + 1, y - 1), (x + 1, y + 1), (x - 1, y + 1)]
    results = []
    for tile in (before, after):
        nw, ne, sw, se, center = tile.terrain_cell(*cell)
        outside = [tuple(map(Fraction, (*p, z))) for p, z in zip(corners, (nw, ne, se, sw), strict=True)]
        peak = tuple(map(Fraction, (x, y, center)))
        faces = [(peak, a, b) for a, b in zip(outside, outside[1:] + outside[:1], strict=True)]
        results.append(exposed_ocean_area(faces, tile))
    return dict(zip(("before", "after"), results, strict=True))


def validate_geometry(before, after):
    stock, candidate = coverage._decode_lod(before.lod_chunks), coverage._decode_lod(after.lod_chunks)
    require(len(stock.heights) == len(candidate.heights) and stock.skirt_bases == candidate.skirt_bases,
            "The candidate changes the native skirt vertex inventory")
    changed = [i for i, pair in enumerate(zip(stock.heights, candidate.heights, strict=True)) if pair[0] != pair[1]]
    require(changed == [LOD_SAMPLE] and candidate.heights[LOD_SAMPLE] == HEIGHT, "Unexpected LOD height edits")
    require(LOD_SAMPLE not in stock.skirt_bases and before.lod_chunks["MLSI"] == after.lod_chunks["MLSI"],
            "The edit unexpectedly changes skirt geometry")
    require(after.mlhd[1:3] == (min(candidate.heights), max(candidate.heights)) and before.mlhd[3:] == after.mlhd[3:],
            "Terrain or liquid and object height limits are invalid")
    points = tuple(coverage._point(i, 0) for i in range(coverage.TERRAIN_COUNT))
    results = []
    for level, ((old, old_skirts), (new, new_skirts), tolerance) in enumerate(zip(
            stock.levels, candidate.levels, (8, 4, 2, 1), strict=True)):
        require(old_skirts == new_skirts and all(LOD_SAMPLE not in face for face in new_skirts),
                f"Level {level} skirt indices or heights changed")
        require(len(new) <= 65536 and all(coverage._cross(*(points[i] for i in face)) < 0 for face in new),
                f"Level {level} has excessive, degenerate or reversed triangles")
        a, b = Counter(map(rotated, old)), Counter(map(rotated, new))
        removed, added = sorted((a - b).elements()), sorted((b - a).elements())
        require(patch_boundary(removed) == patch_boundary(added), f"Level {level} refinement has an open seam")
        incident = [face for face in (a & b) if LOD_SAMPLE in face]
        affected = removed + added + incident
        require(not any(0 in points[v] or 256 in points[v] for face in affected for v in face),
                f"Level {level} refinement has an external tile vertex")
        p = [points[v] for face in affected for v in face] + [POINT]
        left, top = map(min, zip(*p))
        right, bottom = map(max, zip(*p))

        def in_scope(face):
            xs, ys = zip(*(points[v] for v in face))
            return min(xs) <= right and max(xs) >= left and min(ys) <= bottom and max(ys) >= top

        source_faces = [face for face in old if in_scope(face)]
        result_faces = [face for face in new if in_scope(face)]
        before_heights, after_heights = (tuple(map(Fraction, mesh.heights)) for mesh in (stock, candidate))
        desired = after_heights[LOD_SAMPLE] - before_heights[LOD_SAMPLE]
        samples = []
        error = Fraction(0)
        center = None
        for y in range(top, bottom + 1):
            for x in range(left + (left + y) % 2, right + 1, 2):
                coordinate = (x, y)
                source = project(source_faces, points, before_heights, coordinate)
                edited = project(result_faces, points, after_heights, coordinate)
                require((source is None) == (edited is None), f"Level {level} changes coverage at {coordinate}")
                if source is not None:
                    delta = edited - source
                    error = max(error, abs(delta - (desired if coordinate == POINT else 0)))
                    if delta:
                        samples.append({"half_cell": coordinate, "before": float(source), "after": float(edited)})
                    if coordinate == POINT:
                        center = {"before": float(source), "after": float(edited), "requested_slot": HEIGHT,
                                  "referenced": any(LOD_SAMPLE in face for face in new)}
        require(center is not None and error <= tolerance, f"Level {level} failed the sampled terrain delta tolerance")

        def exposure(faces, heights):
            return exposed_ocean_area([[(Fraction(points[v][0]), Fraction(points[v][1]), heights[v]) for v in face]
                                       for face in faces], before)

        results.append({"level": level, "before_triangles": len(old), "after_triangles": len(new),
                        "unchanged_skirt_triangles": len(new_skirts), "removed_faces": removed, "added_faces": added,
                        "changed_projection_samples": samples, "center_projection": center,
                        "maximum_added_error_yards": float(error), "allowed_error_yards": tolerance,
                        "refined_footprint_above_ocean_square_yards": {"before": exposure(removed + incident, before_heights),
                                                                       "after": exposure(added + incident, after_heights)}})
    return {"changed_mlvh_slots": changed, "skirt_base_count": len(candidate.skirt_bases),
            "levels": results, "changed_border_directions": []}


def probe(assets, terrain_tool, output, *, emit=False):
    require(not output.exists() and not output.is_symlink(), "Experiment output directory already exists")
    manifest, sources, tiles, presence, companions = verify_inputs(assets)
    tile = tiles[TILE]
    source = sources[TILE]
    stock_root, stock_lod = (read_asset(assets, source[role]) for role in ("root", "lod"))
    intended, liquid = audit_experiment(tiles, presence)
    root, normal_changes, root_sections = edit_root(stock_root, liquid["terrain_changes"][0])
    masd, liquid["masd_overlay"] = patch_masd(tile.lod_chunks["MASD"], liquid)
    liquid["masd_overlap_comparisons"] = verify_masd_aprons(tiles, masd)
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".forever-shoreline-") as temp:
        scratch = Path(temp)
        inputs = (stock_root, stock_lod, root, None, companions["wdl"], companions["occ"])
        paths = [scratch / filename for filename in ("stock.adt", "stock_lod.adt", "edited.adt", "terrain_lod.adt", "map.wdl", "occ.wdt")]
        for path, contents in zip(paths, inputs, strict=True):
            if contents is not None:
                path.write_bytes(contents)
        tool = subprocess.run([str(terrain_tool.resolve()), *map(str, paths)], capture_output=True, text=True, check=False)
        require(tool.returncode == 0, f"Terrain helper failed ({tool.returncode}): {tool.stderr.strip()}")
        terrain_lod = read_chunks(paths[3].read_bytes())
        require(chunk_map(terrain_lod)["MASD"] == tile.lod_chunks["MASD"], "Terrain helper altered MASD")
        lod = encode_chunks((tag, masd if tag == "MASD" else value) for tag, value in terrain_lod)
        candidate = decode_tile(*TILE, root, lod)
        require(candidate.terrain == intended.terrain and candidate.layers == tile.layers
                and candidate.attributes == tile.attributes, "Reparsed ROOT differs from the authored edit")
        for tag in ("MLLD", "MALP"):
            require(candidate.lod_chunks[tag] == tile.lod_chunks[tag], f"The experiment changed stock {tag}")
        root_comparison = compare_chunks(stock_root, root)
        lod_comparison = compare_chunks(stock_lod, lod)
        require([(row["tag"], row["ordinal"]) for row in root_comparison["changed_chunks"]] == [("MCNK", 33)],
                "Unexpected ROOT chunks changed")
        require(all(row["tag"] in {"MLVH", "MLVI", "MLLL", "MLND", "MLHD", "MASD"}
                    for row in lod_comparison["changed_chunks"]), "Unrelated LOD chunk changed")
        terrain = validate_geometry(tile, candidate)
        report = {"formatVersion": 1, "build": BUILD, "map": "Azeroth", "tile": TILE,
                  "structural_validation": "passed", "native_exact": False,
                  "delivery": "experimental_native_pair" if emit else "report-only",
                  "authenticated_input_count": len(sources) * 2 + 1 + len(companions),
                  "authenticated_tiles": list(sorted(sources)),
                  "unchanged_companions": {"wdt": manifest["wdt"], **manifest["companions"]},
                  "input_root_and_lod": source, "terrain_helper": tool.stdout.splitlines(),
                  "root": {**root_comparison, "mcnk": CHUNK, "mcnk_subchunks": root_sections,
                           "normal_changes": normal_changes, "above_ocean_square_yards": root_exposure(tile, candidate)},
                  "lod": {**lod_comparison, **terrain}, "liquid": liquid,
                  "candidate_files": [source[role]["file"] for role in ("root", "lod")] if emit else []}
        staging = scratch / "delivery"
        staging.mkdir()
        if emit:
            (staging / source["root"]["file"]).write_bytes(root)
            (staging / source["lod"]["file"]).write_bytes(lod)
        (staging / "comparison.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8")
        require(not output.exists() and not output.is_symlink(), "Experiment output directory already exists")
        staging.rename(output)
    print(f"Validated controlled 31,26 shoreline experiment. Published {report['delivery']} to {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--assets", type=Path, required=True, help="exact source files from the 71037 experiment manifest")
    parser.add_argument("--terrain-tool", type=Path, required=True, help="standalone forever_shoreline_terrain build")
    parser.add_argument("--output", type=Path, required=True, help="new directory outside your gameplay client and project data")
    parser.add_argument("--emit-experimental", action="store_true", help="write the validated but non-native-exact ADT pair")
    args = parser.parse_args()
    try:
        probe(args.assets, args.terrain_tool, args.output, emit=args.emit_experimental)
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    main()

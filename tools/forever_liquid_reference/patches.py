# This file is part of Noggit3, licensed under GNU General Public License (version 3).
"""Audit Forever MALP records and generate experimental patch geometry."""

from itertools import combinations, product
from math import gcd, isfinite
from struct import Struct

from .formats import assemble_cells


_MALP = Struct("<4BHHIIffII")
_TESSELLATION = Struct("<II")
_TILE_SIDE = 128
_EDGE_DIRECTIONS = ((0, -1), (1, 0), (0, 1), (-1, 0))


def _first_layers(tile):
    return {point: layers[0] for point, layers in tile.cells.items() if layers}


def _key(layer):
    return layer.type_id, layer.selector


def _rectangle(patch):
    return patch.x0, patch.y0, patch.x1, patch.y1


def _box(points):
    xs, ys = zip(*points)
    return min(xs), min(ys), max(xs) + 1, max(ys) + 1


def _surface(layers):
    minimum, maximum = float("inf"), -float("inf")
    for layer in layers:
        heights = layer.heights
        if heights is None or len(heights) != 4 or not all(map(isfinite, heights)):
            return None
        minimum, maximum = min(minimum, *heights), max(maximum, *heights)
    return (minimum, maximum) if minimum <= maximum else None


def _overlap(a, b):
    width = max(0, min(a[2], b[2]) - max(a[0], b[0]))
    height = max(0, min(a[3], b[3]) - max(a[1], b[1]))
    return width * height


def _groups(points, cells):
    groups = {}
    for point in points:
        groups.setdefault(_key(cells[point]), []).append(point)
    return [(key, _box(group), group) for key, group in sorted(groups.items())]


def _overlap_score(groups):
    return sum(_overlap(a[1], b[1]) for a, b in combinations(groups, 2))


def _candidate_groups(cells):
    """Split overlapping identity boxes into disjoint, tight rectangles.

    A slice is chosen from the box boundaries and two midpoints. This finds
    a deterministic candidate, with stock subdivision compared independently.
    """
    if not cells:
        return []
    pending = [_groups(sorted(cells), cells)]
    result = []
    while pending:
        groups = pending.pop()
        if _overlap_score(groups) == 0:
            result.extend(groups)
            continue

        points = [point for _, _, group in groups for point in group]
        bounds = _box(points)
        best = None
        for axis in range(2):
            lower, upper = bounds[axis], bounds[axis + 2]
            cuts = {(lower + upper) // 2}
            for _, box, _ in groups:
                cuts.update((box[axis], box[axis + 2]))
            for cut in sorted(cuts):
                if not lower < cut < upper:
                    continue
                left, right = [], []
                for point in points:
                    (left if point[axis] < cut else right).append(point)
                if not left or not right:
                    continue
                a, b = _groups(left, cells), _groups(right, cells)
                overlap = _overlap_score(a) + _overlap_score(b)
                area = sum((box[2] - box[0]) * (box[3] - box[1]) for _, box, _ in a + b)
                score = (overlap, len(a) + len(b), area, abs(len(left) - len(right)), axis, cut)
                if best is None or score < best[0]:
                    best = score, a, b
        if best is None:
            raise ValueError("Cannot partition overlapping MALP candidate rectangles.")
        pending.extend(best[1:])
    return sorted(result, key=lambda group: (group[1][1], group[1][0], group[0]))


def _audit(cells, patches):
    coverage = {}
    foreign = set()
    details = []
    for patch in patches:
        x0, y0, x1, y1 = box = _rectangle(patch)
        key = _key(patch)
        matching = {}
        for y in range(y0, y1):
            for x in range(x0, x1):
                point = x, y
                layer = cells.get(point)
                if layer is None:
                    continue
                if _key(layer) != key:
                    foreign.add(point)
                    continue
                coverage[point] = coverage.get(point, 0) + 1
                matching[point] = layer
        height_range = _surface(matching.values())
        details.append({
            "rectangle": box,
            "liquid": key,
            "authored_cells": len(matching),
            "tight_rectangle": bool(matching) and _box(matching) == box,
            "observed_surface_bounds": height_range,
            "stored_surface_bounds": (patch.minimum, patch.maximum),
            "tessellation": list(_TESSELLATION.pack(patch.field8, patch.field12)),
            "trailer": (patch.field24, patch.field28),
        })
    return {
        "records": len(patches),
        "first_layer_cells": len(cells),
        "matched_surface_bounds": sum(record["observed_surface_bounds"] == record["stored_surface_bounds"]
                                      for record in details),
        "missing_cells": len(cells.keys() - coverage.keys()),
        "duplicate_cells": sum(count > 1 for count in coverage.values()),
        "foreign_cells": len(foreign),
        "loose_records": sum(not record["tight_rectangle"] for record in details),
        "rectangle_overlaps": sum(_overlap(_rectangle(a), _rectangle(b)) > 0
                                  for a, b in combinations(patches, 2)),
        "record_details": details,
    }


def _valid_partition(audit):
    return not any(audit[field] for field in ("missing_cells", "duplicate_cells", "foreign_cells", "loose_records",
                                               "rectangle_overlaps"))


def _rectangle_edges(rectangle):
    x0, y0, x1, y1 = rectangle
    # N, E, S, W in the wire order. Each edge is a line and interval.
    return (y0, x0, x1), (x1, y0, y1), (y1, x0, x1), (x0, y0, y1)


def _edges(patch):
    return _rectangle_edges(_rectangle(patch))


def _edge_records(patches, direction):
    boundary = 128 if direction in (1, 2) else 0
    for index, patch in enumerate(patches):
        line, lower, upper = _edges(patch)[direction]
        if line == boundary:
            tessellation = _TESSELLATION.pack(patch.field8, patch.field12)
            yield index, patch, lower, upper, tessellation[direction]


def _internal_edge_tessellation(tile):
    compared = matched = 0
    differing = []
    for (ia, a), (ib, b) in combinations(enumerate(tile.patches), 2):
        tess_a = _TESSELLATION.pack(a.field8, a.field12)
        tess_b = _TESSELLATION.pack(b.field8, b.field12)
        edges_b = _edges(b)
        for direction, (line, lower, upper) in enumerate(_edges(a)):
            opposite = (direction + 2) % 4
            other_line, other_lower, other_upper = edges_b[opposite]
            if line != other_line or max(lower, other_lower) >= min(upper, other_upper):
                continue
            compared += 1
            if tess_a[direction] == tess_b[opposite]:
                matched += 1
            else:
                differing.append({"records": (ia, ib), "edges": (direction, opposite),
                                  "levels": (tess_a[direction], tess_b[opposite])})
    return {"compared": compared, "matched": matched, "differences": differing}


def _rectangle_corners(rectangle):
    # Physical corners are NW, NE, SE, SW. Across all 24 permutations of
    # the wire slots below, only this one matches every stock tile joint.
    x0, y0, x1, y1 = rectangle
    return (x0, y0, 7), (x1, y0, 4), (x1, y1, 5), (x0, y1, 6)


def _patch_corners(patch):
    return _rectangle_corners(_rectangle(patch))


def infer_tessellation(rectangles_by_tile):
    """Infer edge and corner levels from rectangles, with no archived level inputs.

    An explicit empty sequence denotes known empty context. Omitted tiles
    leave boundary levels as lower bounds. Geometry itself is an input to
    this model and need not be the original native subdivision.
    """
    lines, records = {}, {}
    edges, parents = [], []
    for (tx, ty), rectangles in rectangles_by_tile.items():
        origin = tx * _TILE_SIDE, ty * _TILE_SIDE
        local = records[tx, ty] = []
        for rectangle in rectangles:
            x0, y0, x1, y1 = rectangle
            if not (0 <= x0 < x1 <= _TILE_SIDE and 0 <= y0 < y1 <= _TILE_SIDE):
                raise ValueError("Invalid rectangle for MALP tessellation inference.")
            # The common power-of-two divisor of both side lengths sets
            # the rectangle's coarsest grid. Translate it to the 0–7 slot.
            side_divisor = gcd(x1 - x0, y1 - y0)
            base = 8 - (side_divisor & -side_divisor).bit_length()
            local.append((rectangle, len(edges)))
            for direction, (line, lower, upper) in enumerate(_rectangle_edges(rectangle)):
                axis = direction % 2
                dx, dy = _EDGE_DIRECTIONS[direction]
                boundary = _TILE_SIDE if direction in (1, 2) else 0
                unknown = line == boundary and (tx + dx, ty + dy) not in rectangles_by_tile
                key = axis, origin[1 - axis] + line
                index = len(edges)
                lines.setdefault(key, []).append((origin[axis] + lower, origin[axis] + upper, direction, index))
                edges.append((base, unknown))
                parents.append(index)

    def group(index):
        while index != parents[index]:
            parents[index] = parents[parents[index]]
            index = parents[index]
        return index

    for segments in lines.values():
        for (lo, hi, side, a), (other_lo, other_hi, other_side, b) in combinations(segments, 2):
            if (side + 2) % 4 == other_side and max(lo, other_lo) < min(hi, other_hi):
                parents[group(a)] = group(b)

    levels, open_groups = {}, set()
    for index, (base, unknown) in enumerate(edges):
        component = group(index)
        levels[component] = max(levels.get(component, 0), base)
        if unknown:
            open_groups.add(component)

    result = {}
    for (tx, ty), rectangles in records.items():
        local = result[tx, ty] = []
        for rectangle, first_edge in rectangles:
            groups = tuple(group(index) for index in range(first_edge, first_edge + 4))
            predicted = [levels[component] for component in groups] + [0] * 4
            complete = [component not in open_groups for component in groups] + [False] * 4
            for x, y, slot in _rectangle_corners(rectangle):
                world = tx * _TILE_SIDE + x, ty * _TILE_SIDE + y
                incident = {group(edge) for axis in range(2) for lower, upper, _, edge in lines[(axis, world[1 - axis])]
                            if lower <= world[axis] <= upper}
                predicted[slot] = max(levels[component] for component in incident)
                offset_x = (0, -1) if x == 0 else (0, 1) if x == _TILE_SIDE else (0,)
                offset_y = (0, -1) if y == 0 else (0, 1) if y == _TILE_SIDE else (0,)
                known_tiles = all((tx + dx, ty + dy) in rectangles_by_tile for dx, dy in product(offset_x, offset_y))
                complete[slot] = known_tiles and not (incident & open_groups)
            local.append({"levels": tuple(predicted), "complete": tuple(complete)})
    return result


def _inferred_tessellation_audit(tile, neighbors):
    location = tile.x, tile.y
    sources = {(tile.x + dx, tile.y + dy): neighbors[tile.x + dx, tile.y + dy]
               for dx, dy in product((-1, 0, 1), repeat=2) if (tile.x + dx, tile.y + dy) in neighbors}
    sources[location] = tile
    rectangles = {key: tuple(map(_rectangle, source.patches)) for key, source in sources.items()}
    inferred = infer_tessellation(rectangles)[location]
    counters = {name: {"compared": 0, "matched": 0, "complete_context": 0, "complete_matches": 0,
                       "exceeds_native": 0, "differences": []}
                for name in ("edges", "corners")}
    for index, (patch, computed) in enumerate(zip(tile.patches, inferred)):
        stored = _TESSELLATION.pack(patch.field8, patch.field12)
        for slot, (expected, level, complete) in enumerate(zip(stored, computed["levels"], computed["complete"])):
            counter = counters["edges" if slot < 4 else "corners"]
            counter["compared"] += 1
            counter["matched"] += expected == level
            counter["complete_context"] += complete
            counter["complete_matches"] += complete and expected == level
            counter["exceeds_native"] += level > expected
            if expected != level:
                counter["differences"].append({"record": index, "slot": slot, "stored": expected,
                                               "inferred_lower_bound": level, "complete_context": complete})
    return counters


def _is_slicing_partition(boxes):
    """Can any hierarchy of full horizontal or vertical cuts form these boxes?"""
    if len(boxes) < 2:
        return True
    for axis in range(2):
        ordered = sorted(boxes, key=lambda box: box[axis])
        upper = ordered[0][axis + 2]
        for index, box in enumerate(ordered[1:], 1):
            if box[axis] >= upper:
                # Both subsets of a slicing layout must also be slicing, so
                # any valid full cut suffices to decide the property.
                return _is_slicing_partition(ordered[:index]) and _is_slicing_partition(ordered[index:])
            upper = max(upper, box[axis + 2])
    return False


def _first_active_source_records(layers):
    covered = set()
    for layer in layers:
        active = set(assemble_cells((layer,)))
        if first_active := active - covered:
            yield first_active
        covered.update(active)


def _active_runs(cells, axis, within_chunk):
    run = []
    for point in sorted(cells, key=lambda point: (point[1 - axis], point[axis])):
        if run:
            previous = run[-1]
            contiguous = (point[1 - axis] == previous[1 - axis] and point[axis] == previous[axis] + 1)
            crosses_chunk = within_chunk and point[axis] % 8 == 0
            if not contiguous or crosses_chunk or _key(cells[point]) != _key(cells[previous]):
                yield run
                run = []
        run.append(point)
    if run:
        yield run


def _primitive_splits(primitives, assignments):
    compared = split = 0
    first = None
    for points in primitives:
        compared += 1
        records = sorted({assignments[point] for point in points})
        if len(records) <= 1:
            continue
        split += 1
        if first is None:
            first = [{"native_record": index, "example_cell": min(point for point in points if assignments[point] == index)}
                     for index in records]
    return {"compared": compared, "split": split, "first_split": first}


def _source_primitive_audit(tile, cells, patches):
    assignments = {}
    for index, (x0, y0, x1, y1) in enumerate(map(_rectangle, patches)):
        for y in range(y0, y1):
            for x in range(x0, x1):
                if (x, y) in cells:
                    assignments[x, y] = index
    authored_order = tuple(dict.fromkeys(assignments[point] for point in cells))
    return {
        "first_active_mh2o_records": _primitive_splits(_first_active_source_records(tile.layers), assignments),
        "horizontal_runs": _primitive_splits(_active_runs(cells, 0, False), assignments),
        "vertical_runs": _primitive_splits(_active_runs(cells, 1, False), assignments),
        "chunk_bounded_horizontal_runs": _primitive_splits(_active_runs(cells, 0, True), assignments),
        "chunk_bounded_vertical_runs": _primitive_splits(_active_runs(cells, 1, True), assignments),
        "first_active_cell_scan_matches_native_record_order": authored_order == tuple(range(len(patches))),
    }


def _subdivision_audit(tile, cells, audit):
    patches = tile.patches
    boxes = [_rectangle(patch) for patch in patches]
    unobstructed = []
    for i, j in combinations(range(len(patches)), 2):
        if _key(patches[i]) != _key(patches[j]):
            continue
        a, b = boxes[i], boxes[j]
        hull = (min(a[0], b[0]), min(a[1], b[1]), max(a[2], b[2]), max(a[3], b[3]))
        if all(k in (i, j) or not _overlap(hull, box) for k, box in enumerate(boxes)):
            unobstructed.append((i, j))
    return {"native_slicing_partition": _is_slicing_partition(boxes) if boxes else None,
            "unobstructed_same_identity_pair_merges": unobstructed,
            "source_primitives": _source_primitive_audit(tile, cells, patches)
            if boxes and _valid_partition(audit) else None}


def _corner_records(tile):
    for index, patch in enumerate(tile.patches):
        tessellation = _TESSELLATION.pack(patch.field8, patch.field12)
        for x, y, slot in _patch_corners(patch):
            if x in (0, 128) and y in (0, 128):
                yield (tile.x + x // 128, tile.y + y // 128), index, tessellation[slot]


def _corner_tessellation(tile, neighbors):
    compared = matched = 0
    differences = []
    for joint, index, level in _corner_records(tile):
        x, y = joint
        for location in ((x - 1, y - 1), (x, y - 1), (x - 1, y), (x, y)):
            neighbor = neighbors.get(location)
            if neighbor is None or location == (tile.x, tile.y):
                continue
            for other_joint, other_index, other_level in _corner_records(neighbor):
                if joint != other_joint:
                    continue
                compared += 1
                if level == other_level:
                    matched += 1
                else:
                    differences.append({"neighbor": location, "joint": joint, "records": (index, other_index),
                                        "levels": (level, other_level)})
    return {"compared": compared, "matched": matched, "differences": differences}


def _corner_maxima(tile, neighbors):
    # An incident edge includes its endpoints and may pass through a
    # T-junction. Compare the maximum over all available neighboring edges.
    lines = {}
    sources = [tile]
    for dx, dy in product((-1, 0, 1), repeat=2):
        if (dx or dy) and (peer := neighbors.get((tile.x + dx, tile.y + dy))) is not None:
            sources.append(peer)
    for source in sources:
        origin = (source.x * _TILE_SIDE, source.y * _TILE_SIDE)
        for patch in source.patches:
            tessellation = _TESSELLATION.pack(patch.field8, patch.field12)
            for direction, (line, lower, upper) in enumerate(_edges(patch)):
                axis = direction % 2
                key = axis, origin[1 - axis] + line
                lines.setdefault(key, []).append((origin[axis] + lower, origin[axis] + upper, tessellation[direction]))

    compared = matched = 0
    differing = []
    for index, patch in enumerate(tile.patches):
        tessellation = _TESSELLATION.pack(patch.field8, patch.field12)
        for x, y, slot in _patch_corners(patch):
            world = (tile.x * _TILE_SIDE + x, tile.y * _TILE_SIDE + y)
            maximum = max(level for axis in range(2) for low, high, level in lines[(axis, world[1 - axis])]
                          if low <= world[axis] <= high)
            compared += 1
            if tessellation[slot] == maximum:
                matched += 1
            else:
                differing.append({"record": index, "cell_corner": (x, y), "slot": slot,
                                  "stored": tessellation[slot], "max_incident_edge": maximum})
    return {"compared": compared, "matched": matched, "differences": differing}


def _seam_tessellation(tile, neighbors):
    compared = matched = same_liquid = same_liquid_matches = 0
    differing = []
    for direction, (dx, dy) in enumerate(_EDGE_DIRECTIONS):
        neighbor = neighbors.get((tile.x + dx, tile.y + dy))
        if neighbor is None:
            continue
        opposite = (direction + 2) % 4
        other = tuple(_edge_records(neighbor.patches, opposite))
        for index, patch, lower, upper, tessellation in _edge_records(tile.patches, direction):
            for other_index, other_patch, other_lower, other_upper, other_level in other:
                if max(lower, other_lower) >= min(upper, other_upper):
                    continue
                compared += 1
                is_same_liquid = _key(patch) == _key(other_patch)
                same_liquid += is_same_liquid
                if tessellation == other_level:
                    matched += 1
                    same_liquid_matches += is_same_liquid
                else:
                    differing.append({"neighbor": (neighbor.x, neighbor.y), "edge": direction,
                                      "records": (index, other_index), "levels": (tessellation, other_level)})
    return {"compared": compared, "matched": matched, "same_liquid": same_liquid,
            "same_liquid_matches": same_liquid_matches, "differences": differing,
            "corners": _corner_tessellation(tile, neighbors), "internal_edges": _internal_edge_tessellation(tile),
            "corner_from_incident_edges": _corner_maxima(tile, neighbors)}


def _candidate(cells):
    return [{"rectangle": bounds, "liquid": key, "authored_cells": len(points),
             "surface_bounds": _surface(cells[point] for point in points), "tessellation": None}
            for key, bounds, points in _candidate_groups(cells)]


def candidate_geometry(cell_layers):
    """Generate geometry solely from a first-active authored liquid map."""
    return _candidate({point: layers[0] for point, layers in cell_layers.items() if layers})


def _representation(tile, cells):
    if tile.legacy_mesh:
        return "mixed_unverified" if tile.patches else "legacy_liquid_mesh"
    if tile.patches:
        return "pbr_patches"
    return "missing_malp" if cells else "dry"


def analyze(tile, neighbors):
    cells = _first_layers(tile)
    representation = _representation(tile, cells)
    stock = _audit(cells, tile.patches)
    candidate = [] if tile.legacy_mesh else _candidate(cells)
    expected = sorted((_key(patch), _rectangle(patch)) for patch in tile.patches)
    geometry = sorted((record["liquid"], record["rectangle"]) for record in candidate)
    return {**stock, "representation": representation, "candidate_records": len(candidate),
            "candidate_exact_geometry": geometry == expected if tile.patches and not tile.legacy_mesh else None,
            "subdivision": _subdivision_audit(tile, cells, stock),
            "inferred_tessellation": _inferred_tessellation_audit(tile, neighbors),
            "seam_tessellation": _seam_tessellation(tile, neighbors)}


def generate(tile, neighbors):
    """Return sidecar data. Native patch tessellation is not synthesized."""
    cells = _first_layers(tile)
    representation = _representation(tile, cells)
    stock = _audit(cells, tile.patches)
    candidate = [] if tile.legacy_mesh else _candidate(cells)
    native = tile.lod_chunks.get("MALP")
    reference = {"status": "unverified" if native is not None else "absent"}
    if (representation == "pbr_patches" and native is not None
            and stock["matched_surface_bounds"] == stock["records"] and _valid_partition(stock)):
        replay = bytearray()
        for patch, detail in zip(tile.patches, stock["record_details"]):
            replay.extend(_MALP.pack(*_rectangle(patch), *_key(patch), patch.field8, patch.field12,
                                     *detail["observed_surface_bounds"], patch.field24, patch.field28))
        if replay == native:
            reference = {"status": "authored_topology_and_tessellation_reused", "payload_hex": replay.hex()}

    return {"representation": representation, "stock_layout_replay": reference,
            "candidate": {"records": candidate, "native_binary_available": False,
                          "within_reference_record_budget": len(candidate) <= 256,
                          "unverified": ("native subdivision", "native record order", "native tessellation")},
            "seam_tessellation": _seam_tessellation(tile, neighbors)}


def generate_authored(tile, neighbors, *, pbr):
    """Generate purely authored patch sidecars without reading stock patches."""
    candidate = []
    if pbr:
        local = tile.x, tile.y
        candidate = candidate_geometry(tile.cells)
        rectangles = {location: tuple(record["rectangle"] for record in candidate_geometry(peer.cells))
                      for location, peer in neighbors.items() if location != local}
        rectangles[local] = tuple(record["rectangle"] for record in candidate)
        tessellation = infer_tessellation(rectangles)[local]
        for record, inferred in zip(candidate, tessellation):
            levels, complete = inferred["levels"], inferred["complete"]
            record["tessellation"] = tuple(level if known or level == 7 else None
                                           for level, known in zip(levels, complete))
            record["tessellation_lower_bounds"] = levels
            record["tessellation_context_complete"] = complete
    representation = "pbr_candidate" if pbr else "unsupported_liquid_profile" if tile.cells else "dry"
    return {"representation": representation,
            "candidate": {"records": candidate, "native_binary_available": False,
                          "within_reference_record_budget": len(candidate) <= 256,
                          "unverified": ("native subdivision", "native record order", "omitted neighbor geometry")}}

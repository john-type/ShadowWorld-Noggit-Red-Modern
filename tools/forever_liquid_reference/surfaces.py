"""Compare dense MASD heights with authored water and candidate extensions."""

from functools import lru_cache
from math import cos, inf, isqrt, nextafter, sin
from struct import pack, unpack, unpack_from

from .formats import RASTER_SIDE, SIDE, float32
from .shoreline import SATURATED_DISTANCE, half_word, nearest_seeds


def _source_window(tile, neighbors):
    rectangle_cache = {}
    active, rectangular, depth, known = [], [], [], []
    for row in range(RASTER_SIDE):
        dy, y = divmod(row - 2, SIDE)
        for col in range(RASTER_SIDE):
            dx, x = divmod(col - 2, SIDE)
            key = tile.x + dx, tile.y + dy
            owner = tile if (dx, dy) == (0, 0) else neighbors.get(key)
            known.append(owner is not None)
            if owner is None:
                active.append(None)
                rectangular.append(None)
                depth.append(None)
                continue
            authored = owner.cells.get((x, y), ())
            height = (max(layer.heights[0] for layer in authored)
                      if authored and all(layer.heights is not None for layer in authored) else None)
            active.append(height)
            if height is None:
                depth.append(None if authored else 0.0)
            else:
                depth.append(max(0.0, float32(height - max(owner.terrain_cell(x, y)))))
            if key not in rectangle_cache:
                values = {}
                for layer in owner.layers:
                    if layer.heights is None:
                        continue
                    for ly in range(layer.height):
                        for lx in range(layer.width):
                            point = 8 * layer.chunk_x + layer.x + lx, 8 * layer.chunk_y + layer.y + ly
                            height = layer.heights[ly * (layer.width + 1) + lx]
                            values[point] = max(values.get(point, height), height)
                rectangle_cache[key] = values
            rectangular.append(rectangle_cache[key].get((x, y)))
    return active, rectangular, depth, known


@lru_cache(maxsize=16)
def _extension(active_positions):
    return nearest_seeds(active_positions, RASTER_SIDE)


def _nearest_active(active, known, *, descending_y=False):
    sources = frozenset((i % RASTER_SIDE, i // RASTER_SIDE) for i, height in enumerate(active) if height is not None)
    if not sources:
        missing = [None] * len(active)
        return missing, missing
    if descending_y:
        last = RASTER_SIDE - 1
        reflected = _extension(frozenset((x, last - y) for x, y in sources))
        nearest = [(sx, last - sy) for y in range(last, -1, -1)
                   for sx, sy in reflected[y * RASTER_SIDE:(y + 1) * RASTER_SIDE]]
    else:
        nearest = _extension(sources)
    heights = [None if not available else active[source[1] * RASTER_SIDE + source[0]]
               for source, available in zip(nearest, known)]
    return heights, nearest


def _metric(native, proposed, active, known, field="surface"):
    result = {"active_compared": 0, "active_matches": 0, "outside_active_compared": 0,
              "outside_active_matches": 0, "unknown_owner_compared": 0, "halfway_differences": 0,
              "first_differences": []}
    for i, (sample, height) in enumerate(zip(native, proposed)):
        if height is None:
            continue
        if not known[i]:
            result["unknown_owner_compared"] += 1
            continue
        prefix = "active" if active[i] is not None else "outside_active"
        result[prefix + "_compared"] += 1
        original_height = getattr(sample, field)
        original, candidate = half_word(original_height), half_word(height)
        result[prefix + "_matches"] += original == candidate
        if original != candidate:
            quantized, = unpack("<e", pack("<H", candidate))
            result["halfway_differences"] += abs(original - candidate) == 1 and height == (quantized + original_height) / 2
            if len(result["first_differences"]) < 8:
                result["first_differences"].append({"raster": [i % RASTER_SIDE, i // RASTER_SIDE],
                                                    "native_word": original, "candidate_word": candidate})
    return result


def _nearest_differences(native, active, candidate, nearest, unknown_sources):
    active_words = {half_word(height) for height in active if height is not None}
    result = {"outside_active_differences": 0, "other_equally_near_height": 0, "apron_differences": 0,
              "outside_active_with_competing_unknown_source": 0, "differences_with_competing_unknown_source": 0,
              "stock_height_absent_from_active_window": 0, "first_differences": []}
    for i, (sample, height, source) in enumerate(zip(native, candidate, nearest)):
        if height is None or active[i] is not None:
            continue
        x, y = i % RASTER_SIDE, i // RASTER_SIDE
        distance = (x - source[0]) ** 2 + (y - source[1]) ** 2
        unresolved = unknown_sources[i]
        could_supply = unresolved is not None and (x - unresolved[0]) ** 2 + (y - unresolved[1]) ** 2 <= distance
        result["outside_active_with_competing_unknown_source"] += could_supply
        stock, proposed = half_word(sample.surface), half_word(height)
        if stock == proposed:
            continue
        result["outside_active_differences"] += 1
        result["differences_with_competing_unknown_source"] += could_supply
        result["apron_differences"] += x < 2 or y < 2 or x >= SIDE + 2 or y >= SIDE + 2
        result["stock_height_absent_from_active_window"] += stock not in active_words
        radius = isqrt(distance)
        tied = set()
        for nx in range(max(0, x - radius), min(RASTER_SIDE, x + radius + 1)):
            dy_squared = distance - (x - nx) ** 2
            dy = isqrt(dy_squared)
            if dy * dy == dy_squared:
                tied.update((nx, ny) for ny in (y - dy, y + dy) if 0 <= ny < RASTER_SIDE)
        other_height = any(
            (other := active[ny * RASTER_SIDE + nx]) is not None and half_word(other) == stock
            for nx, ny in tied
        )
        result["other_equally_near_height"] += other_height
        if len(result["first_differences"]) < 8:
            result["first_differences"].append({"raster": (x, y), "native_word": stock,
                                                "candidate_word": proposed, "candidate_source": source,
                                                "equally_near_stock_height": other_height,
                                                "competing_unknown_source": unresolved if could_supply else None,
                                                "stock_height_in_active_window": stock in active_words})
    return result


def _relative_rounding_interval(value):
    # Binary32 offsets are rounded around the center of adjacent values.
    # A closed interval is conservative at an exact round-to-even boundary.
    word, = unpack("<I", pack("<f", value))
    if value == 0:
        return -2.0 ** -150, 2.0 ** -150
    direction = 1 if value > 0 else -1
    prior, = unpack("<f", pack("<I", word - direction))
    following, = unpack("<f", pack("<I", word + direction))
    if prior == -inf:
        prior = -(2.0 ** 128)
    if following == inf:
        following = 2.0 ** 128
    return (prior + value) / 2, (following + value) / 2


def mcvt_depth_interval(base, relatives, water):
    """Depth interval compatible with v18 binary32 relative-height encoding.

    This assumes the given base and water values are exact. It tests the
    loss of source precision from rounding each offset, not runtime order.
    """
    intervals = [_relative_rounding_interval(offset) for offset in relatives]
    lower_ground = max(nextafter(base + low, -inf) for low, _ in intervals)
    upper_ground = max(nextafter(base + high, inf) for _, high in intervals)
    return (max(0.0, nextafter(water - upper_ground, -inf)),
            max(0.0, nextafter(water - lower_ground, inf)))


def _owner_depth_interval(tile, x, y, water):
    encoding = getattr(tile, "terrain_encoding", None)
    if encoding is None or water is None:
        return None
    base, offsets = encoding[(y // 8) * 16 + x // 8]
    vertex = (y % 8) * 17 + x % 8
    relatives = [unpack_from("<f", offsets, 4 * (vertex + i))[0] for i in (0, 1, 17, 18, 9)]
    return mcvt_depth_interval(base, relatives, water)


def _depth_midpoints(tile, depths, active, known, neighbors=None):
    report = {"binary16_midpoints": 0, "nearest_even_matches": 0,
              "midpoint_mismatches": 0, "non_midpoint_mismatches": 0,
              "mcvt_interval_tested": 0, "mcvt_interval_compatible": 0,
              "unique_owner_cell_mismatches": 0, "first_differences": []}
    owner_cells = set()
    for i, (sample, depth) in enumerate(zip(tile.masd, depths)):
        if not known[i] or depth is None:
            continue
        expected = half_word(depth)
        native = half_word(sample.depth)
        rounded, = unpack("<e", pack("<H", expected))
        midpoint = False
        if rounded != depth:
            adjacent = expected + (1 if depth > rounded else -1)
            if 0 <= adjacent <= 0x7BFF:
                other, = unpack("<e", pack("<H", adjacent))
                midpoint = depth == (rounded + other) / 2
        if midpoint:
            report["binary16_midpoints"] += 1
            report["nearest_even_matches"] += native == expected
        if native == expected:
            continue
        report["midpoint_mismatches" if midpoint else "non_midpoint_mismatches"] += 1
        raster_x, raster_y = i % RASTER_SIDE, i // RASTER_SIDE
        offset_x, cell_x = divmod(raster_x - 2, SIDE)
        offset_y, cell_y = divmod(raster_y - 2, SIDE)
        owner = tile.x + offset_x, tile.y + offset_y
        owner_cells.add((*owner, cell_x, cell_y))
        source = tile if owner == (tile.x, tile.y) else (neighbors or {}).get(owner)
        depth_interval = _owner_depth_interval(source, cell_x, cell_y, active[i])
        compatible = None
        if depth_interval is not None:
            limits = tuple(half_word(min(value, SATURATED_DISTANCE)) for value in depth_interval)
            compatible = limits[0] <= native <= limits[1]
            report["mcvt_interval_tested"] += 1
            report["mcvt_interval_compatible"] += compatible
        if len(report["first_differences"]) < 8:
            report["first_differences"].append({"raster": (raster_x, raster_y), "owner": owner,
                                                "owner_cell": (cell_x, cell_y), "water": active[i],
                                                "depth_before_binary16": depth, "midpoint": midpoint,
                                                "mcvt_depth_interval": depth_interval,
                                                "stock_word_in_mcvt_interval": compatible,
                                                "candidate_word": expected, "stock_word": native})
    report["unique_owner_cell_mismatches"] = len(owner_cells)
    return report


def analyze(tile, neighbors):
    if not tile.masd:
        return {"present": False}
    active, rectangular, depth, known = _source_window(tile, neighbors)
    # Decode the native vectors only for a diagnostic oracle. The generator
    # deliberately avoids these labels, since they are unavailable for edits.
    stock_seed_surface = []
    for i, sample in enumerate(tile.masd):
        distance, angle, _, _ = sample
        x = i % RASTER_SIDE + round(abs(distance) * sin(angle))
        y = i // RASTER_SIDE + round(abs(distance) * cos(angle))
        if abs(distance) == SATURATED_DISTANCE or not (0 <= x < RASTER_SIDE and 0 <= y < RASTER_SIDE):
            stock_seed_surface.append(None)
            continue
        point = y * RASTER_SIDE + x
        stock_seed_surface.append(active[point] if tile.masd[point].distance == 0 else None)
    nearest_heights, sources = _nearest_active(active, known)
    alternate_heights, alternate_sources = _nearest_active(active, known, descending_y=True)
    unknown_positions = frozenset((i % RASTER_SIDE, i // RASTER_SIDE)
                                  for i, sample in enumerate(depth) if sample is None)
    unknown_sources = _extension(unknown_positions) if unknown_positions else [None] * len(active)
    return {
        "present": True,
        "unknown_owner_cells": known.count(False),
        "depth_from_root": _metric(tile.masd, depth, active, known, "depth"),
        "depth_word_diagnostics": _depth_midpoints(tile, depth, active, known, neighbors),
        "highest_active_nw": _metric(tile.masd, active, active, known),
        "highest_layer_rectangle_nw": _metric(tile.masd, rectangular, active, known),
        "nearest_active_nw": _metric(tile.masd, nearest_heights, active, known),
        "nearest_active_differences": _nearest_differences(
            tile.masd, active, nearest_heights, sources, unknown_sources),
        "nearest_active_x_asc_y_desc_nw": _metric(tile.masd, alternate_heights, active, known),
        "nearest_active_x_asc_y_desc_differences": _nearest_differences(
            tile.masd, active, alternate_heights, alternate_sources, unknown_sources),
        "archived_shore_seed_surface": _metric(tile.masd, stock_seed_surface, active, known),
    }


def generate(tile, neighbors, *, pbr=None):
    if pbr is None:
        pbr = bool(tile.patches)
    if not pbr:
        return {"status": "unsupported_layout", "height_words": [], "depth_words": []}
    active, _, depth, known = _source_window(tile, neighbors)
    heights, _ = _nearest_active(active, known)
    return {
        "status": "experimental",
        "algorithm": "highest authored active NW height, extended from nearest active cell",
        "size": [RASTER_SIDE, RASTER_SIDE],
        "complete_source_window": all(known),
        "depth_words": [half_word(value) if value is not None else None for value in depth],
        "height_words": [half_word(height) if height is not None else None
                         for height in heights],
    }

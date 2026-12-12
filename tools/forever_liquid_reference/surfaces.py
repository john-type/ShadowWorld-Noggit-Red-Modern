"""Compare dense MASD heights with authored water and candidate extensions."""

from functools import lru_cache
from math import cos, isqrt, sin
from struct import pack, unpack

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


def _nearest_active(active, known):
    sources = frozenset((i % RASTER_SIDE, i // RASTER_SIDE) for i, height in enumerate(active) if height is not None)
    if not sources:
        missing = [None] * len(active)
        return missing, missing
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


def _nearest_differences(native, active, candidate, nearest):
    result = {"outside_active_differences": 0, "other_equally_near_height": 0, "apron_differences": 0}
    for i, (sample, height, source) in enumerate(zip(native, candidate, nearest)):
        if height is None or active[i] is not None or half_word(sample.surface) == half_word(height):
            continue
        result["outside_active_differences"] += 1
        x, y = i % RASTER_SIDE, i // RASTER_SIDE
        result["apron_differences"] += x < 2 or y < 2 or x >= SIDE + 2 or y >= SIDE + 2
        distance = (x - source[0]) ** 2 + (y - source[1]) ** 2
        radius = isqrt(distance)
        tied = set()
        for nx in range(max(0, x - radius), min(RASTER_SIDE, x + radius + 1)):
            dy_squared = distance - (x - nx) ** 2
            dy = isqrt(dy_squared)
            if dy * dy == dy_squared:
                tied.update((nx, ny) for ny in (y - dy, y + dy) if 0 <= ny < RASTER_SIDE)
        result["other_equally_near_height"] += any(
            (other := active[ny * RASTER_SIDE + nx]) is not None and half_word(other) == half_word(sample.surface)
            for nx, ny in tied
        )
    return result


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
    return {
        "present": True,
        "unknown_owner_cells": known.count(False),
        "depth_from_root": _metric(tile.masd, depth, active, known, "depth"),
        "highest_active_nw": _metric(tile.masd, active, active, known),
        "highest_layer_rectangle_nw": _metric(tile.masd, rectangular, active, known),
        "nearest_active_nw": _metric(tile.masd, nearest_heights, active, known),
        "nearest_active_differences": _nearest_differences(tile.masd, active, nearest_heights, sources),
        "archived_shore_seed_surface": _metric(tile.masd, stock_seed_surface, active, known),
    }


def generate(tile, neighbors):
    if not tile.patches:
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

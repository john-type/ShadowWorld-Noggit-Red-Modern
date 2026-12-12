"""Measure stock terrain and skirt projections over authored liquid cells."""

from dataclasses import dataclass
from fractions import Fraction
from math import ldexp
from struct import iter_unpack

from .formats import FormatError, SIDE, Tile, floats


OUTER_COUNT = (SIDE + 1) ** 2
TERRAIN_COUNT = OUTER_COUNT + SIDE ** 2
LAYOUTS = ("YOuter/ZeroCorner", "YOuter/MaxCorner", "XOuter/ZeroCorner", "XOuter/MaxCorner")


@dataclass(frozen=True)
class LodMesh:
    heights: tuple
    skirt_bases: tuple
    levels: tuple


def _decode_lod(chunks):
    required = ("MLVH", "MLSI", "MLVI", "MLLL")
    if not all(tag in chunks for tag in required):
        raise FormatError("terrain coverage needs MLVH, MLSI, MLVI and MLLL")
    heights, bases, indices, levels = (chunks[tag] for tag in required)
    if (len(heights) % 4 or not TERRAIN_COUNT <= len(heights) // 4 <= 65536
            or len(bases) % 2 or len(indices) % 2 or len(levels) != 80):
        raise FormatError("invalid terrain LOD coverage table size")
    heights = floats(tuple(value for value, in iter_unpack("<f", heights)), "MLVH height")
    bases = tuple(value for value, in iter_unpack("<H", bases))[:len(heights) - TERRAIN_COUNT]
    if len(heights) != TERRAIN_COUNT + len(bases) or any(value >= TERRAIN_COUNT for value in bases):
        raise FormatError("MLSI does not map all skirt heights to terrain vertices")

    def faces(start, count, limit):
        if count % 3 or (count and start + count > len(indices) // 2):
            raise FormatError("invalid MLLL triangle range")
        result = tuple(iter_unpack("<3H", indices[2 * start:2 * (start + count)]))
        if any(vertex >= limit for face in result for vertex in face):
            raise FormatError("invalid MLVI vertex in terrain or skirt face")
        return result

    groups = tuple((faces(ground, ground_count, TERRAIN_COUNT),
                    faces(skirt, skirt_count, len(heights)))
                   for _, ground, ground_count, skirt_count, skirt in iter_unpack("<5I", levels))
    return LodMesh(heights, bases, groups)


def _point(vertex, layout):
    if vertex < OUTER_COUNT:
        x, y = 2 * (vertex % (SIDE + 1)), 2 * (vertex // (SIDE + 1))
    else:
        center = vertex - OUTER_COUNT
        x, y = 2 * (center % SIDE) + 1, 2 * (center // SIDE) + 1
    if layout & 1:
        x, y = 2 * SIDE - x, 2 * SIDE - y
    if layout & 2:
        x, y = y, x
    return x, y


def _root_height(tile, point):
    x, y = (axis // 2 for axis in point)
    chunk_x, chunk_y = min(x // 8, 15), min(y // 8, 15)
    sample = (y - chunk_y * 8) * 17 + x - chunk_x * 8
    return tile.terrain[chunk_y * 16 + chunk_x][sample + (9 if point[0] & 1 else 0)]


def _layout(tile, mesh):
    scores = {}
    for orientation, name in enumerate(LAYOUTS):
        exact = near = 0
        for vertex, height in enumerate(mesh.heights[:TERRAIN_COUNT]):
            gap = abs(height - _root_height(tile, _point(vertex, orientation)))
            exact += gap == 0
            near += gap <= 0.01
        scores[name] = {"exact": exact, "within_0.01_yards": near}
    ranked = sorted(range(len(LAYOUTS)), key=lambda i: scores[LAYOUTS[i]]["within_0.01_yards"], reverse=True)
    best, runner_up = (scores[LAYOUTS[i]]["within_0.01_yards"] for i in ranked[:2])
    # Apply the editor's orientation confidence margins to the fixed grid.
    # Skirt heights are excluded so the score doesn't assume a skirt depth.
    accepted = best * 2 >= TERRAIN_COUNT and (best - runner_up) * 20 >= TERRAIN_COUNT
    return (ranked[0] if accepted else None), {
        "selected": LAYOUTS[ranked[0]] if accepted else None,
        "compared_fixed_grid_samples": TERRAIN_COUNT,
        "layouts": scores,
    }


def _cross(a, b, p):
    return (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])


def _box(points, centers):
    xs, ys = zip(*points)
    if centers:
        return (range(min(xs) // 2, (max(xs) + 1) // 2),
                range(min(ys) // 2, (max(ys) + 1) // 2))
    return (range(max(0, (min(xs) - 1) // 2), min(SIDE, max(xs) // 2 + 1)),
            range(max(0, (min(ys) - 1) // 2), min(SIDE, max(ys) // 2 + 1)))


def _integer_height(height):
    # Every finite binary32 value is an integer multiple of 2^-149.
    return int(ldexp(height, 149))


def _centers(faces, points, heights, water):
    estimates, multiple, conflicting = {}, set(), set()
    degenerate = 0
    for face in faces:
        a, b, c = triangle = tuple(points[v] for v in face)
        area = _cross(a, b, c)
        if not area:
            degenerate += 1
            continue
        orientation = 1 if area > 0 else -1
        area = abs(area)
        xs, ys = _box(triangle, centers=True)
        z0, z1, z2 = (heights[v] for v in face)
        for y in ys:
            for x in xs:
                cell = (x, y)
                if cell not in water:
                    continue
                p = (2 * x + 1, 2 * y + 1)
                w0 = _cross(b, c, p) * orientation
                w1 = _cross(c, a, p) * orientation
                w2 = area - w0 - w1
                if min(w0, w1, w2) < 0:
                    continue
                numerator = z0 * w0 + z1 * w1 + z2 * w2
                if cell not in estimates:
                    estimates[cell] = numerator, area
                else:
                    multiple.add(cell)
                    previous, previous_area = estimates[cell]
                    if previous * area != numerator * previous_area:
                        conflicting.add(cell)

    counts = {
        "with_liquid_height": len(water),
        "without_terrain_face": len(water) - len(estimates),
        "with_multiple_closed_faces": len(multiple),
        "with_conflicting_face_heights": len(conflicting),
        "compared": len(estimates) - len(conflicting),
        "both_below_liquid": 0,
        "only_root_below_liquid": 0,
        "only_lod_below_liquid": 0,
        "neither_below_liquid": 0,
        "root_at_liquid_height": 0,
        "lod_at_liquid_height": 0,
        "opposite_sides_of_corner_height_range": 0,
        "datum_disagreements_within_corner_height_range": 0,
        "datum_disagreements_at_constant_height": 0,
    }
    for cell, (numerator, area) in estimates.items():
        if cell in conflicting:
            continue
        liquid, root_center, low, high = water[cell]
        root_below, lod_below = root_center < liquid, numerator < liquid * area
        label = ("both_below_liquid" if root_below and lod_below else
                 "only_root_below_liquid" if root_below else
                 "only_lod_below_liquid" if lod_below else "neither_below_liquid")
        counts[label] += 1
        counts["root_at_liquid_height"] += root_center == liquid
        counts["lod_at_liquid_height"] += numerator == liquid * area
        if root_below != lod_below:
            separated = ((root_center < low and numerator > high * area)
                         or (root_center > high and numerator < low * area))
            key = ("opposite_sides_of_corner_height_range" if separated
                   else "datum_disagreements_within_corner_height_range")
            counts[key] += 1
            counts["datum_disagreements_at_constant_height"] += low == high
    return counts, degenerate


def _line_contact(a, b, cell):
    """Classify a closed axis-aligned cell's overlap with a finite line segment."""
    low, high = Fraction(0), Fraction(1)
    for start, end, grid in zip(a, b, cell):
        minimum, maximum = 2 * grid, 2 * grid + 2
        if start == end:
            if not minimum <= start <= maximum:
                return None
            continue
        span = end - start
        lo, hi = sorted((Fraction(minimum - start, span), Fraction(maximum - start, span)))
        low, high = max(low, lo), min(high, hi)
        if low > high:
            return None
    return "point" if a == b or low == high else "segment"


def _triangle_contact(triangle, area, cell):
    x, y = cell
    corners = ((2 * x, 2 * y), (2 * x + 2, 2 * y), (2 * x, 2 * y + 2), (2 * x + 2, 2 * y + 2))
    sign = 1 if area > 0 else -1
    # The cell axes were already tested by the bounding box.
    return all(max(sign * _cross(a, b, point) for point in corners) >= 0
               for a, b in zip(triangle, triangle[1:] + triangle[:1]))


def _skirts(faces, points, authored):
    counts = {"vertical_projected_faces": 0, "noncollinear_projected_faces": 0,
              "point_only_contacts": 0, "segment_contacts": 0, "noncollinear_face_contacts": 0}
    touched = set()
    for face in faces:
        a, b, c = triangle = tuple(points[v] for v in face)
        area = _cross(a, b, c)
        if area:
            counts["noncollinear_projected_faces"] += 1
        else:
            counts["vertical_projected_faces"] += 1
            first, last = min(triangle), max(triangle)
        xs, ys = _box(triangle, centers=False)
        for y in ys:
            for x in xs:
                cell = (x, y)
                if cell not in authored:
                    continue
                if area:
                    category = "noncollinear_face_contacts" if _triangle_contact(triangle, area, cell) else None
                else:
                    contact = _line_contact(first, last, cell)
                    category = {"point": "point_only_contacts", "segment": "segment_contacts"}.get(contact)
                if category:
                    counts[category] += 1
                    touched.add(cell)
    counts["distinct_touched_liquid_cells"] = len(touched)
    return counts


def analyze(tile: Tile) -> dict:
    """Measure authored liquid against stock ROOT and each native LOD."""
    mesh = _decode_lod(tile.lod_chunks)
    layout, layout_report = _layout(tile, mesh)
    report = {"orientation": layout_report, "authored_liquid_cells": len(tile.cells), "levels": []}
    if layout is None:
        report["status"] = "unverified_orientation"
        return report

    # Measure against the highest authored upper-left datum. The highest
    # active layer is also bounded by max(layer minimum) and max(layer maximum)
    # for interpolation from the four corners. This leaves the client layer
    # selection and rendered surface unresolved.
    water = {}
    for cell, layers in tile.cells.items():
        if layers and all(layer.heights is not None for layer in layers):
            water[cell] = (
                _integer_height(max(layer.heights[0] for layer in layers)),
                _integer_height(tile.terrain_cell(*cell)[4]),
                _integer_height(max(min(layer.heights) for layer in layers)),
                _integer_height(max(max(layer.heights) for layer in layers)),
            )
    report["status"] = "measured"
    report["liquid_cells_without_decoded_height"] = len(tile.cells) - len(water)
    points = [_point(vertex, layout) for vertex in range(TERRAIN_COUNT)]
    points.extend(points[base] for base in mesh.skirt_bases)
    heights = tuple(_integer_height(height) for height in mesh.heights)
    for level, (terrain, skirts) in enumerate(mesh.levels):
        center_report, degenerate = _centers(terrain, points, heights, water)
        report["levels"].append({
            "level": level,
            "terrain_faces": len(terrain),
            "degenerate_terrain_faces": degenerate,
            "skirt_faces": len(skirts),
            "center_comparison": center_report,
            "skirt_projection": _skirts(skirts, points, tile.cells),
        })
    return report

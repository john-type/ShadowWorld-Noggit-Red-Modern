"""Study native Forever MASD shoreline seeds and candidate distance fields."""

from bisect import bisect_left, bisect_right
from functools import lru_cache
from math import atan2, cos, copysign, isqrt, sin, sqrt
from struct import pack, unpack

from .formats import float32


TILE_SIDE = 128
APRON = 2
SIDE = TILE_SIDE + 2 * APRON
SATURATED_DISTANCE = 65504.0


def half_word(value):
    """Return the little-endian IEEE binary16 word for a finite number."""
    return unpack("<H", pack("<e", value))[0]


def cell_seed(terrain, water):
    """Candidate wet sign and shore seed. Water is the highest active NW height."""
    if water is None:
        return False, False
    wet_sign = min(terrain[:4]) < water
    return wet_sign, wet_sign and max(terrain) >= water


def _derived_window(tile, neighbors, observe_active=None):
    wet_signs, seeds = [], set()
    for y in range(SIDE):
        dy, cy = divmod(y - APRON, TILE_SIDE)
        for x in range(SIDE):
            dx, cx = divmod(x - APRON, TILE_SIDE)
            owner = tile if not (dx or dy) else neighbors.get((tile.x + dx, tile.y + dy))
            if owner is None:
                wet_signs.append(None)
                continue
            layers = owner.cells.get((cx, cy), ())
            if not layers:
                wet_signs.append(False)
                continue
            if any(layer.heights is None for layer in layers):
                wet_signs.append(None)
                continue
            water = max(layer.heights[0] for layer in layers)
            terrain = owner.terrain_cell(cx, cy)
            if observe_active is not None:
                observe_active(y * SIDE + x, terrain, layers, water)
            wet, seed = cell_seed(terrain, water)
            wet_signs.append(wet)
            if seed:
                seeds.add((x, y))
    return wet_signs, seeds


@lru_cache(maxsize=8)
def _distance_words(side):
    return tuple(half_word(float32(sqrt(d2))) for d2 in range(2 * (side - 1) ** 2 + 1))


@lru_cache(maxsize=8)
def _roundtrip_squared_distances(side):
    return tuple(unpack("<e", pack("<H", word))[0] ** 2 for word in _distance_words(side))


def _row_profile(seeds, side):
    rows = [[] for _ in range(side)]
    for x, y in seeds:
        if not (0 <= x < side and 0 <= y < side):
            raise ValueError("shore seed lies outside the raster")
        rows[y].append(x)
    return tuple((y, tuple(sorted(columns))) for y, columns in enumerate(rows) if columns)


def _nearest_columns(rows, side):
    columns = []
    for x in range(side):
        column = []
        for y, points in rows:
            at = bisect_left(points, x)
            near = points[min(at, len(points) - 1)]
            if at and x - points[at - 1] <= abs(x - near):
                near = points[at - 1]
            column.append((near, y, (near - x) ** 2))
        columns.append(column)
    return columns


def nearest_seeds(seeds, side=SIDE, ties="x_then_y"):
    """Exact squared distance transform with deterministic coordinate tie rules."""
    if ties not in {"x_then_y", "y_then_x"}:
        raise ValueError("unknown nearest-seed tie rule")
    if ties == "y_then_x":
        coordinates = nearest_seeds({(y, x) for x, y in seeds}, side)
        return [None if (p := coordinates[x * side + y]) is None else (p[1], p[0])
                for y in range(side) for x in range(side)]
    columns = _nearest_columns(_row_profile(seeds, side), side)
    output = []
    for y in range(side):
        for column in columns:
            best_d2, best = 2 * side ** 2, None
            for sx, sy, dx2 in column:
                dy = y - sy
                distance = dx2 + dy * dy
                if distance < best_d2 or (distance == best_d2 and (sx, sy) < best):
                    best_d2, best = distance, (sx, sy)
            output.append(best)
    return output


def _rounded_nearest(seeds, nearest, side=SIDE):
    """Minimize the encoded distance before using x-then-y ordering."""
    distance_words = _distance_words(side)
    rows = _row_profile(seeds, side)
    output = []
    for i, seed in enumerate(nearest):
        if seed is None:
            output.append(None)
            continue
        x, y = i % side, i // side
        minimum = (seed[0] - x) ** 2 + (seed[1] - y) ** 2
        limit = bisect_right(distance_words, distance_words[minimum]) - 1
        if limit == minimum:
            output.append(seed)
            continue
        best = seed
        for sy, points in rows:
            span = limit - (sy - y) ** 2
            if span < 0:
                continue
            radius = isqrt(span)
            first = bisect_left(points, x - radius)
            if first < len(points) and points[first] <= x + radius:
                best = min(best, (points[first], sy))
        output.append(best)
    return output


def vector_sweep(seeds, side=SIDE):
    """Approximate Euclidean propagation using two raster sweeps and row revisits."""
    seeds = tuple(seeds)
    _row_profile(seeds, side)  # Validate the source points before indexing.
    coordinates = [None] * (side * side)
    for x, y in seeds:
        coordinates[y * side + x] = (x, y)

    def merge(x, y, adjacent):
        position = y * side + x
        best = coordinates[position]
        distance = 2 * side ** 2 if best is None else (best[0] - x) ** 2 + (best[1] - y) ** 2
        for nx, ny in adjacent:
            if not (0 <= nx < side and 0 <= ny < side):
                continue
            seed = coordinates[ny * side + nx]
            if seed is None:
                continue
            d2 = (seed[0] - x) ** 2 + (seed[1] - y) ** 2
            if d2 < distance or (d2 == distance and seed < best):
                best, distance = seed, d2
        coordinates[position] = best

    for step, indices in ((1, range(side)), (-1, range(side - 1, -1, -1))):
        for y in indices:
            for x in indices:
                merge(x, y, ((x - step, y), (x - step, y - step), (x, y - step), (x + step, y - step)))
            for x in reversed(indices):
                merge(x, y, ((x + step, y),))
    return coordinates


def _halved_steps(initial):
    steps = []
    while initial:
        steps.append(initial)
        initial //= 2
    return tuple(steps)


def jump_flood(seeds, side=SIDE, *, steps=None, score="squared", ties="x_then_y",
               edge="skip", last_neighbors="all"):
    """Experimental synchronous propagation with explicit stencil and tie rules."""
    seeds = tuple(seeds)
    _row_profile(seeds, side)
    if steps is None:
        steps = _halved_steps(1 << max(0, (side - 1).bit_length() - 1))
    else:
        steps = tuple(steps)
    if not steps or any(not isinstance(step, int) or not 0 < step <= side for step in steps):
        raise ValueError("invalid jump-flood steps")
    if (score not in {"squared", "binary16_distance", "rounded_incumbent"}
            or ties not in {"x_then_y", "y_then_x", "first", "last"}):
        raise ValueError("invalid jump-flood distance or tie rule")
    if edge not in {"skip", "clamp"} or last_neighbors not in {"all", "cross", "horizontal", "vertical"}:
        raise ValueError("invalid jump-flood window or stencil")
    ids = [-1] * (side * side)
    for x, y in seeds:
        ids[y * side + x] = x * side + y
    if not seeds:
        return [None] * (side * side)
    words = _distance_words(side) if score == "binary16_distance" else None
    incumbents = _roundtrip_squared_distances(side) if score == "rounded_incumbent" else None

    def window(axis, jump):
        if edge == "clamp":
            return tuple(min(side - 1, max(0, axis + delta)) for delta in (-jump, 0, jump))
        return tuple(value for value in (axis - jump, axis, axis + jump) if 0 <= value < side)

    for stage, jump in enumerate(steps):
        prior, ids = ids, ids.copy()
        neighbors = last_neighbors if stage + 1 == len(steps) else "all"
        x_limits = [window(x, jump) if neighbors != "vertical" else (x,) for x in range(side)]
        for y in range(side):
            rows = window(y, jump) if neighbors != "horizontal" else (y,)
            for x, columns in enumerate(x_limits):
                at = y * side + x
                best, distance, best_order = -1, float("inf"), 0
                if incumbents is not None and prior[at] >= 0:
                    best = prior[at]
                    sx, sy = divmod(best, side)
                    distance = incumbents[(sx - x) ** 2 + (sy - y) ** 2]
                for ny in rows:
                    row = ny * side
                    for column in columns:
                        if neighbors == "cross" and ny != y and column != x:
                            continue
                        source = prior[row + column]
                        if source < 0:
                            continue
                        sx, sy = divmod(source, side)
                        d2 = (sx - x) ** 2 + (sy - y) ** 2
                        candidate = d2 if words is None else words[d2]
                        order = sy * side + sx if ties == "y_then_x" else source
                        preferred = ties == "last" or (ties != "first" and order < best_order)
                        if candidate < distance or (candidate == distance and preferred):
                            best, distance, best_order = source, candidate, order
                ids[at] = best
    return [None if source < 0 else divmod(source, side) for source in ids]


def seed_order_conflicts(seeds, native, nearest, side=SIDE):
    """Find direct contradictions to a fixed seed priority at exact ties."""
    if len(native) != side ** 2 or len(nearest) != side ** 2:
        raise ValueError("invalid raster size for a seed-order comparison")
    rows = tuple((y, set(xs)) for y, xs in _row_profile(seeds, side))
    seen, conflicts = {}, set()
    samples_with_ties, examples = 0, []
    for i, (chosen, exact) in enumerate(zip(native, nearest)):
        if chosen is None or exact is None:
            continue
        x, y = i % side, i // side
        minimum = (exact[0] - x) ** 2 + (exact[1] - y) ** 2
        if (chosen[0] - x) ** 2 + (chosen[1] - y) ** 2 != minimum:
            continue
        sample_has_tie = False
        for sy, xs in rows:
            horizontal = minimum - (sy - y) ** 2
            if horizontal < 0:
                continue
            offset = isqrt(horizontal)
            if offset * offset != horizontal:
                continue
            for sx in (x - offset, x + offset) if offset else (x,):
                alternate = sx, sy
                if sx not in xs or alternate == chosen:
                    continue
                sample_has_tie = True
                previous = seen.get((alternate, chosen))
                pair = tuple(sorted((chosen, alternate)))
                if previous is not None and pair not in conflicts:
                    conflicts.add(pair)
                    if len(examples) < 8:
                        examples.append({"first_raster": previous, "first_choice": alternate,
                                         "second_raster": (x, y), "second_choice": chosen})
                seen.setdefault((chosen, alternate), (x, y))
        samples_with_ties += sample_has_tie
    return {"native_exact_tie_samples": samples_with_ties, "contradictory_seed_pairs": len(conflicts),
            "first_conflicts": examples}


def _recover_stock(sample, x, y):
    distance, angle, *_ = sample
    return x + round(sin(angle) * abs(distance)), y + round(cos(angle) * abs(distance))


@lru_cache(maxsize=4 * SIDE ** 2)
def _encode_offset(dx, dy):
    # The native angle passes through binary32 before binary16. Direct
    # binary64-to-binary16 differs at the 95/-61 lattice offset, for example.
    return half_word(float32(sqrt(dx * dx + dy * dy))), half_word(float32(atan2(dx, dy)))


def _encode_vector(source, x, y, signed_wet):
    dx, dy = source[0] - x, source[1] - y
    magnitude, direction = _encode_offset(dx, dy)
    return magnitude | (0 if signed_wet else 0x8000), direction


def _propagation_models(seeds):
    nearest = nearest_seeds(seeds)
    return {
        "exact_euclidean_x_then_y": nearest,
        "exact_euclidean_y_then_x": nearest_seeds(seeds, ties="y_then_x"),
        "encoded_distance_x_then_y": _rounded_nearest(seeds, nearest),
        "vector_sweep_x_then_y": vector_sweep(seeds),
        "jump_flood_x_then_y": jump_flood(seeds),
        "jump_flood_tile_halves": jump_flood(seeds, steps=_halved_steps(SIDE // 2)),
        "jump_flood_binary16_score": jump_flood(seeds, score="binary16_distance"),
        "jump_flood_horizontal_correction": jump_flood(
            seeds, steps=(*_halved_steps(128), 2), last_neighbors="horizontal"),
        "jump_flood_rounded_incumbent": jump_flood(
            seeds, steps=(*_halved_steps(128), 1), score="rounded_incumbent"),
    }


def _squared_distance(source, x, y):
    return (source[0] - x) ** 2 + (source[1] - y) ** 2


def compare_edit(before, after, before_neighbors, after_neighbors):
    """Measure a single added-seed candidate against a complete stock MASD field.

    All tested models must agree on the sparse delta and match the observed
    predecessor for every changed label. Consensus is experimental evidence:
    none of these selection models reproduces all stock rasters.
    """
    if (before.x, before.y) != (after.x, after.y):
        raise ValueError("MASD propagation comparison requires the same tile")
    report = {"status": "unsupported_edit", "native_exact": False, "changes": [], "models": {}}
    if len(before.masd) != SIDE ** 2 or "MALP" not in before.lod_chunks:
        return report
    old_signs, old_seeds = _derived_window(before, before_neighbors)
    new_signs, new_seeds = _derived_window(after, after_neighbors)
    added, removed = new_seeds - old_seeds, old_seeds - new_seeds
    report.update(old_seed_count=len(old_seeds), new_seed_count=len(new_seeds),
                  added_seeds=sorted(added), removed_seeds=sorted(removed),
                  unknown_source_samples=sum(old is None or new is None
                                             for old, new in zip(old_signs, new_signs)),
                  sign_change_count=sum(old != new for old, new in zip(old_signs, new_signs)
                                        if old is not None and new is not None))
    if report["unknown_source_samples"]:
        report["status"] = "incomplete_source_window"
        return report
    if not old_seeds or len(added) != 1 or removed or report["sign_change_count"]:
        return report
    added_seed, = added
    report["added_seed"] = list(added_seed)
    stock_seeds = {(i % SIDE, i // SIDE) for i, sample in enumerate(before.masd) if sample[0] == 0}
    if old_seeds != stock_seeds:
        report["status"] = "stock_reference_disagreement"
        return report
    stock_labels, stock_words = [], []
    for i, (sample, sign) in enumerate(zip(before.masd, old_signs)):
        x, y = i % SIDE, i // SIDE
        label = _recover_stock(sample, x, y)
        observed_words = half_word(sample[0]), half_word(sample[1])
        if label not in old_seeds or observed_words != _encode_vector(label, x, y, sign):
            report["status"] = "stock_reference_disagreement"
            return report
        stock_labels.append(label)
        stock_words.append(observed_words)

    old_models, new_models = _propagation_models(old_seeds), _propagation_models(new_seeds)
    nearest = old_models["exact_euclidean_x_then_y"]
    exact_ties = []
    strict_count = 0
    for i, nearest_seed in enumerate(nearest):
        x, y = i % SIDE, i // SIDE
        new_distance, old_distance = (_squared_distance(seed, x, y) for seed in (added_seed, nearest_seed))
        strict_count += new_distance < old_distance
        if new_distance == old_distance:
            exact_ties.append([x, y])
    report["strict_nearest_candidate_count"] = strict_count
    report["equal_nearest_candidate_count"] = len(exact_ties)
    report["equal_nearest_candidates"] = exact_ties

    def get_change(index, new_label):
        x, y = index % SIDE, index // SIDE
        old_distance, old_direction = stock_words[index]
        new_distance, new_direction = _encode_vector(new_label, x, y, new_signs[index])
        return {"index": index, "raster": [x, y],
                "stock_seed": list(stock_labels[index]), "candidate_seed": list(new_label),
                "old_distance": old_distance, "new_distance": new_distance,
                "old_direction": old_direction, "new_direction": new_direction}

    consensus = None
    any_predecessor_disagreement = any_model_disagreement = False
    for name, old_labels in old_models.items():
        new_labels = new_models[name]
        changed = [i for i, (old, new) in enumerate(zip(old_labels, new_labels)) if old != new]
        changes = [get_change(i, new_labels[i]) for i in changed]
        baseline_disagreements = sum(label != stock for label, stock in zip(old_labels, stock_labels))
        predecessor_disagreements = sum(old_labels[i] != stock_labels[i] for i in changed)
        report["models"][name] = {
            "changed_labels": len(changes), "distance_changes": sum(
                row["old_distance"] != row["new_distance"] for row in changes),
            "direction_changes": sum(row["old_direction"] != row["new_direction"] for row in changes),
            "whole_stock_label_disagreements": baseline_disagreements,
            "changed_predecessor_disagreements": predecessor_disagreements,
        }
        any_predecessor_disagreement |= predecessor_disagreements != 0
        if consensus is None:
            consensus = changes
        else:
            any_model_disagreement |= changes != consensus
    if any_predecessor_disagreement or any_model_disagreement:
        report["status"] = "model_disagreement"
        return report
    if not consensus or any(row["candidate_seed"] != list(added_seed) for row in consensus):
        return report
    x_coordinates, y_coordinates = zip(*(row["raster"] for row in consensus))
    report.update(status="consensus_candidate", changes=consensus,
                  shared_apron_change_count=sum(x < 2 * APRON or x >= TILE_SIDE or
                                                y < 2 * APRON or y >= TILE_SIDE
                                                for x, y in zip(x_coordinates, y_coordinates)),
                  raster_bounds=[min(x_coordinates), min(y_coordinates), max(x_coordinates), max(y_coordinates)])
    return report


def _comparison(samples, labels, known_sources):
    result = dict(compared=0, distance_matches=0, signed_distance_matches=0,
                  direction_matches=0, selected_seed_matches=0, equal_distance_other_seed=0,
                  closer_than_native=0, farther_than_native=0,
                  largest_native_distance_excess_cells=0.0,
                  largest_candidate_distance_excess_cells=0.0,
                  first_differences=[])
    for i, (sample, label, native) in enumerate(zip(samples, labels, known_sources)):
        if label is None:
            continue
        x, y = i % SIDE, i // SIDE
        distance, direction, *_ = sample
        wet_sign = copysign(1., distance) > 0
        encoded_distance, encoded_direction = _encode_vector(label, x, y, wet_sign)
        distance_matches = (encoded_distance & 0x7fff) == (half_word(distance) & 0x7fff)
        direction_matches = encoded_direction == half_word(direction)
        result["compared"] += 1
        result["distance_matches"] += distance_matches
        result["signed_distance_matches"] += encoded_distance == half_word(distance)
        result["direction_matches"] += direction_matches
        if native is not None:
            result["selected_seed_matches"] += label == native
            proposed = (label[0] - x) ** 2 + (label[1] - y) ** 2
            original = (native[0] - x) ** 2 + (native[1] - y) ** 2
            result["equal_distance_other_seed"] += label != native and proposed == original
            result["closer_than_native"] += proposed < original
            result["farther_than_native"] += proposed > original
            if proposed != original:
                difference = sqrt(original) - sqrt(proposed)
                result["largest_native_distance_excess_cells"] = max(result["largest_native_distance_excess_cells"], difference)
                result["largest_candidate_distance_excess_cells"] = max(result["largest_candidate_distance_excess_cells"], -difference)
        if (not distance_matches or not direction_matches) and len(result["first_differences"]) < 8:
            result["first_differences"].append({"raster": [x, y], "native_seed": native,
                "candidate_seed": label, "native_words": [half_word(distance), half_word(direction)],
                "candidate_words": [encoded_distance, encoded_direction]})
    return result


def generate(tile, neighbors, *, pbr=None):
    """Return scratch-only planes; explicit PBR permits a purely authored input."""
    wet_signs, seeds = _derived_window(tile, neighbors)
    layout = getattr(tile, "lod_chunks", None)
    unsupported_stock = (layout is not None and "MALP" not in layout
                         and (tile.cells or {"MLLN", "MLLI", "MLLV"} & layout.keys()))
    if pbr is False or (pbr is None and unsupported_stock):
        return {"status": "unsupported_layout", "size": [SIDE, SIDE], "apron": APRON, "seed_count": len(seeds),
                "unknown_source_cells": wet_signs.count(None), "distance_words": [], "direction_words": [],
                "complete_source_window": None not in wet_signs}
    labels = nearest_seeds(seeds)
    distance_words, direction_words = [], []
    full_wet_saturation = not seeds and all(wet is True for wet in wet_signs)
    for i, (wet, label) in enumerate(zip(wet_signs, labels)):
        if full_wet_saturation:
            distance, direction = half_word(SATURATED_DISTANCE), 0
        elif wet is None or label is None:
            distance, direction = None, None
        else:
            distance, direction = _encode_vector(label, i % SIDE, i // SIDE, wet)
        distance_words.append(distance)
        direction_words.append(direction)
    return {"status": "experimental", "algorithm": "exact Euclidean, x-then-y ties",
            "size": [SIDE, SIDE], "apron": APRON, "seed_count": len(seeds),
            "unknown_source_cells": wet_signs.count(None), "distance_words": distance_words,
            "direction_words": direction_words,
            "full_wet_saturation_candidate": full_wet_saturation,
            "complete_source_window": None not in wet_signs}


def analyze(tile, neighbors):
    """Compare seed predicates and distance-label alternatives against native data."""
    if not tile.masd:
        wet_signs, predicted_seeds = _derived_window(tile, neighbors)
        return {"present": False, "derived_seed_count": len(predicted_seeds),
                "unknown_source_cells": wet_signs.count(None)}
    if len(tile.masd) != SIDE * SIDE:
        raise ValueError("unexpected MASD raster size")
    seed_predicates = dict(active_cells=0, highest_upper_left_matches=0, first_active_layer_matches=0,
                           highest_liquid_corner_matches=0, center_in_eligibility_matches=0,
                           center_omitted_for_zero_seed_matches=0)

    def compare_predicates(position, terrain, layers, water):
        native_distance = tile.masd[position][0]
        native = copysign(1.0, native_distance) > 0, native_distance == 0
        center_eligible = min(terrain) < water
        seed_predicates["active_cells"] += 1
        seed_predicates["highest_upper_left_matches"] += cell_seed(terrain, water) == native
        seed_predicates["first_active_layer_matches"] += cell_seed(terrain, layers[0].heights[0]) == native
        seed_predicates["highest_liquid_corner_matches"] += cell_seed(
            terrain, max(max(layer.heights) for layer in layers)) == native
        seed_predicates["center_in_eligibility_matches"] += (center_eligible, center_eligible and max(terrain) >= water) == native
        seed_predicates["center_omitted_for_zero_seed_matches"] += cell_seed(terrain[:4], water) == native

    wet_signs, predicted_seeds = _derived_window(tile, neighbors, compare_predicates)
    seeds = {(i % SIDE, i // SIDE) for i, (d, *_) in enumerate(tile.masd) if d == 0}
    full_wet_saturation = not seeds and all(d == SATURATED_DISTANCE and half_word(angle) == 0
                                           for d, angle, *_ in tile.masd)
    recover = [_recover_stock(sample, i % SIDE, i // SIDE) for i, sample in enumerate(tile.masd)]
    native_sources = [seed if seed in seeds else None for seed in recover]
    classification = dict(known=0, unsigned_zero_tested=0, seed_matches=0, nonzero_sign_tested=0,
                          nonzero_sign_matches=0, false_positive_seeds=0, missed_seeds=0,
                          first_seed_differences=[])
    for i, (wet, sample) in enumerate(zip(wet_signs, tile.masd)):
        if wet is None:
            continue
        x, y = i % SIDE, i // SIDE
        point = (x, y)
        stock_seed, derived_seed = point in seeds, point in predicted_seeds
        classification["known"] += 1
        classification["unsigned_zero_tested"] += 1
        classification["seed_matches"] += stock_seed == derived_seed
        classification["false_positive_seeds"] += derived_seed and not stock_seed
        classification["missed_seeds"] += stock_seed and not derived_seed
        if stock_seed != derived_seed and len(classification["first_seed_differences"]) < 8:
            classification["first_seed_differences"].append({"raster": point, "native_seed": stock_seed,
                                                              "derived_seed": derived_seed})
        if sample[0] != 0:
            classification["nonzero_sign_tested"] += 1
            classification["nonzero_sign_matches"] += (sample[0] > 0) == wet

    algorithms = _propagation_models(seeds)
    nearest = algorithms["exact_euclidean_x_then_y"]
    # These tests isolate propagation from seed classification. Generation
    # never takes seeds from the native raster it is intended to reproduce.
    return {"present": True, "stock_seed_count": len(seeds), "derived_seed_count": len(predicted_seeds),
            "unknown_source_cells": wet_signs.count(None), "seed_classification": classification,
            "candidate_seed_predicates_on_known_active_cells": seed_predicates,
            "native_seed_encoding": _comparison(tile.masd, native_sources, native_sources),
            "native_exact_tie_order": seed_order_conflicts(seeds, native_sources, nearest),
            "native_full_wet_saturation": full_wet_saturation,
            "recognized_saturation_samples": SIDE * SIDE if full_wet_saturation else 0,
            "unresolved_native_labels": 0 if full_wet_saturation else native_sources.count(None),
            "algorithms_using_observed_seeds": {name: _comparison(tile.masd, labels, native_sources)
                                                for name, labels in algorithms.items()}}

# This file is part of Noggit3, licensed under GNU General Public License (version 3).
"""Read-only 71037 MH2O attributes and MLLD depth/visibility reference."""

from itertools import groupby
from math import floor
from struct import pack

from .formats import SIDE, decode_mlld as decode_mlld, float32

CELL_COUNT = SIDE * SIDE
NATIVE_OCEAN = (1250, 42)
MAGMA_WITHOUT_DEPTH = {(7, selector) for selector in (5941, 5942, 5943, 5944, 5945, 6015)}
MAX_RUN = 0x7FFF
FULL_ATTRIBUTES = ((1 << 64) - 1,) * 2


def encode_rle(raw):
    """Reproduce the observed stock packet boundaries, including the tail byte."""
    result = bytearray()
    literals = bytearray()

    def flush_literals():
        if literals:
            result.extend(pack(">H", len(literals)))
            result.extend(literals)
            literals.clear()

    def append_literal(value):
        literals.append(value)
        if len(literals) == MAX_RUN:
            flush_literals()

    for value, group in groupby(raw):
        count = sum(1 for _ in group)
        if count >= 2:
            flush_literals()
        while count >= 2:
            run = min(count, MAX_RUN)
            result.extend(pack(">HB", run | 0x8000, value))
            count -= run
        if count:
            append_literal(value)

    if len(literals) > 1:
        last = literals.pop()
        flush_literals()
        literals.append(last)
    flush_literals()
    return bytes(result)


def encode_mlld(depth, visibility):
    """Encode RLE depth and choose a visibility stream from the observed profiles."""
    if len(depth) != CELL_COUNT or len(visibility) != CELL_COUNT:
        raise ValueError("MLLD requires two 128×128 expanded rasters")
    if any(visible not in (0, 1) for visible in visibility):
        raise ValueError("MLLD visibility samples must be 0 or 1")
    packed = bytearray(CELL_COUNT // 8)
    for index, visible in enumerate(visibility):
        packed[index // 8] |= visible << (index % 8)
    depth_stream = encode_rle(depth)
    visibility_stream = encode_rle(packed)
    encoding = 7
    if len(visibility_stream) > len(packed):
        encoding = 3
        visibility_stream = bytes(packed)
    result = pack("<IHHI", encoding, len(depth_stream), len(visibility_stream), 0)
    result += depth_stream + visibility_stream
    return result + bytes(-len(result) % 4)


def _depth_at(x, y, layer):
    if layer.depths is None:
        # Slow Magma's observed height/UV vertices have no depth plane. Its
        # three stock MLLD controls emit zero depth even in visible cells.
        return 0 if (layer.type_id, layer.selector) in MAGMA_WITHOUT_DEPTH else None
    corners = [value for index, value in enumerate(layer.depths)
               if (x != 0 or index % 2 == 0) and (x != SIDE - 1 or index % 2 == 1)
               and (y != 0 or index < 2) and (y != SIDE - 1 or index >= 2)]
    return sum(corners) // len(corners)


def _rasters(tile):
    depth = bytearray(CELL_COUNT)
    visibility = bytearray(CELL_COUNT)
    unknown = []
    for (x, y), layers in sorted(tile.cells.items()):
        index = y * SIDE + x
        visibility[index] = 1
        value = _depth_at(x, y, layers[0])
        if value is None:
            unknown.append(index)
        else:
            depth[index] = value
    return bytes(depth), bytes(visibility), unknown


def candidate_mlld(tile):
    """Generate normalized rasters from authored order, independent of stock LOD."""
    depth, visibility, unknown = _rasters(tile)
    if unknown:
        raise ValueError("Cannot derive MLLD depth from an unsupported MH2O layout")
    return depth, visibility


def _attribute_candidates(tile):
    """Derive bits across all layers, independent of first-layer MLLD depth."""
    covered = {}
    candidates = {}
    unknown = set()
    for (x, y), layers in tile.cells.items():
        chunk = x // 8, y // 8
        bit = 1 << ((y % 8) * 8 + x % 8)
        covered[chunk] = covered.get(chunk, 0) | bit
        marine = [layer for layer in layers if (layer.type_id, layer.selector) == NATIVE_OCEAN]
        terrestrial_heights = tile.terrain_cell(x, y)[:4]
        # The corpus contains no exact-threshold sample that distinguishes
        # strict >1 from >=1. Preserve this as a candidate, not a format claim.
        fishable = bool(marine) or any(
            layer.heights is not None and all(h - z > 1 for h, z in zip(layer.heights, terrestrial_heights))
            for layer in layers
        )
        fatigue = any(layer.depths is not None and max(layer.depths) == 255 for layer in marine)
        if ((not fishable and any(layer.heights is None for layer in layers))
                or (not fatigue and any(layer.depths is None for layer in marine))):
            unknown.add(chunk)
        prior_fishable, prior_fatigue = candidates.get(chunk, (0, 0))
        candidates[chunk] = (prior_fishable | (bit if fishable else 0), prior_fatigue | (bit if fatigue else 0))
    # In the stock corpus a completely covered, fully fishable and deep
    # chunk omits the descriptor instead of emitting two full masks.
    return {chunk: flags for chunk, flags in candidates.items()
            if chunk not in unknown and flags != FULL_ATTRIBUTES}, covered, unknown


def candidate_mh2o_attributes(tile):
    """Generate known attribute records without modifying their ROOT container."""
    candidates, _, unknown = _attribute_candidates(tile)
    if unknown:
        raise ValueError("Cannot derive MH2O attributes from an unsupported liquid layout")
    return candidates


def candidate_vertex_depths(tile):
    """Derive native format 0 vertex bytes without reading the original depths."""
    result = []
    for index, layer in enumerate(tile.layers):
        key = layer.type_id, layer.selector
        if layer.vertex_format != 0 or layer.heights is None:
            continue
        ocean = key == NATIVE_OCEAN
        terrain = tile.terrain[layer.chunk_y * 16 + layer.chunk_x]
        candidate = bytearray()
        for vertex, water in enumerate(layer.heights):
            y, x = divmod(vertex, layer.width + 1)
            ground = terrain[(layer.y + y) * 17 + layer.x + x]
            gap = water - ground
            if gap <= 0:
                candidate.append(0)
            elif gap >= 255:
                candidate.append(255)
            else:
                # Preserve the intermediate binary32 operations demonstrated
                # by the stock corpus, including samples near byte boundaries.
                gap = float32(gap)
                scaled = float32(float32(gap / 7) * 12) if ocean else float32(gap * 9)
                candidate.append(min(255, floor(scaled) + int(ocean)))
        result.append((index, layer, bytes(candidate)))
    return result


def _vertex_candidates(tile):
    return [(index, layer, candidate) for index, layer, candidate in candidate_vertex_depths(tile)
            if layer.depths is not None]


def _vertex_comparison(tile, candidates):
    report = {"ocean_samples": 0, "ocean_mismatches": 0, "non_ocean_samples": 0,
              "non_ocean_mismatches": 0, "other_layers": len(tile.layers) - len(candidates),
              "referenced_samples": 0, "referenced_mismatches": 0,
              "unreferenced_samples": 0, "unreferenced_mismatches": 0, "unreferenced_stock_nonzero": 0,
              "mismatch_examples": []}
    for _, layer, candidate in candidates:
        key = layer.type_id, layer.selector
        category = "ocean" if key == NATIVE_OCEAN else "non_ocean"
        report[f"{category}_samples"] += len(candidate)
        full_mask = (1 << (layer.width * layer.height)) - 1
        full = layer.mask & full_mask == full_mask
        for vertex, (value, stock) in enumerate(zip(candidate, layer.depths)):
            y, x = divmod(vertex, layer.width + 1)
            referenced = full or any(0 <= col < layer.width and 0 <= row < layer.height
                                     and layer.mask & (1 << (row * layer.width + col))
                                     for row in (y - 1, y) for col in (x - 1, x))
            coverage = "referenced" if referenced else "unreferenced"
            report[f"{coverage}_samples"] += 1
            report["unreferenced_stock_nonzero"] += not referenced and stock != 0
            if value != stock:
                report[f"{category}_mismatches"] += 1
                report[f"{coverage}_mismatches"] += 1
                if len(report["mismatch_examples"]) < 12:
                    report["mismatch_examples"].append({"chunk": (layer.chunk_x, layer.chunk_y),
                                                        "liquid": key, "vertex": (x, y),
                                                        "referenced_by_mask": referenced,
                                                        "candidate": value, "stock": stock})
    return report


def _attribute_metrics(tile, candidates, covered, unknown):
    """Report both effective masks and stock attribute record presence."""
    counts = {"authored_chunks": len(tile.attributes),
              "wet_chunks_without_attributes": len(covered.keys() - tile.attributes.keys()),
              "fishable_bits": 0, "fatigue_bits": 0, "bits_outside_coverage": 0,
              "candidate_records": len(candidates), "unsupported_chunks": len(unknown),
              "record_mismatches": 0, "fishable_mismatches": 0, "fatigue_mismatches": 0}
    for chunk, (fishable, fatigue) in tile.attributes.items():
        mask = covered.get(chunk, 0)
        counts["fishable_bits"] += fishable.bit_count()
        counts["fatigue_bits"] += fatigue.bit_count()
        counts["bits_outside_coverage"] += ((fishable | fatigue) & ~mask).bit_count()
    for chunk in (covered.keys() | tile.attributes.keys()) - unknown:
        old_masks = tile.attributes.get(chunk)
        new_masks = candidates.get(chunk)
        counts["record_mismatches"] += old_masks != new_masks
        old_fishable, old_fatigue = old_masks or FULL_ATTRIBUTES
        new_fishable, new_fatigue = new_masks or FULL_ATTRIBUTES
        counts["fishable_mismatches"] += (old_fishable ^ new_fishable).bit_count()
        counts["fatigue_mismatches"] += (old_fatigue ^ new_fatigue).bit_count()
    counts["status"] = "unsupported" if unknown else "mismatch" if counts["record_mismatches"] else "matched"
    return counts


def _compare(candidate, stock, ignore=()):
    ignored = set(ignore)
    different = [i for i, (value, original) in enumerate(zip(candidate, stock))
                 if value != original and i not in ignored]
    return len(different), [[i % SIDE, i // SIDE, candidate[i], stock[i]] for i in different[:12]]


def _analysis(tile, rasters, attributes, vertices):
    depth, visibility, unknown = rasters
    report = {"cells": len(tile.cells), "attributes": _attribute_metrics(tile, *attributes),
              "mh2o_vertex_depth": _vertex_comparison(tile, vertices),
              "unsupported_depth_cells": len(unknown), "depth_mismatches": None,
              "visibility_mismatches": None, "raw_mlld_equal": None,
              "canonical_stock_rle_equal": None}
    stock = tile.lod_chunks.get("MLLD")
    if stock is None:
        report["status"] = "missing_stock" if tile.cells else "dry"
        return report
    if len(tile.depth) != CELL_COUNT or len(tile.visibility) != CELL_COUNT:
        report["status"] = "unsupported_stock"
        return report
    report["canonical_stock_rle_equal"] = encode_mlld(tile.depth, tile.visibility) == stock
    count, examples = _compare(depth, tile.depth, unknown)
    report["depth_mismatches"] = count
    report["depth_mismatch_examples"] = examples
    count, examples = _compare(visibility, tile.visibility)
    report["visibility_mismatches"] = count
    report["visibility_mismatch_examples"] = examples
    if unknown:
        report["status"] = "unsupported_depth"
    else:
        report["raw_mlld_equal"] = encode_mlld(depth, visibility) == stock
        report["status"] = "matched"
        if report["depth_mismatches"] or report["visibility_mismatches"]:
            report["status"] = "mismatch"
        elif not report["raw_mlld_equal"]:
            report["status"] = "normalized_match"
    return report


def analyze(tile, neighbors):
    """Report decoded content and compressed byte matches separately."""
    return _analysis(tile, _rasters(tile), _attribute_candidates(tile), _vertex_candidates(tile))


def generate(tile, neighbors):
    """Generate isolated candidate payloads and report their stock comparisons."""
    rasters, attributes = _rasters(tile), _attribute_candidates(tile)
    vertices = _vertex_candidates(tile)
    depth, visibility, unknown = rasters
    masks, _, unknown_attributes = attributes
    report = _analysis(tile, rasters, attributes, vertices)
    if tile.cells and not unknown:
        report["mlld_hex"] = encode_mlld(depth, visibility).hex()
    if not unknown_attributes:
        report["mh2o_attribute_records"] = [
            {"chunk": chunk, "payload_hex": pack("<QQ", *pair).hex()}
            for chunk, pair in sorted(masks.items())
        ]
    report["mh2o_vertex_depth_records"] = [
        {"layer_index": index, "chunk": (layer.chunk_x, layer.chunk_y),
         "liquid": (layer.type_id, layer.selector), "payload_hex": candidate.hex(),
         "stock_equal": candidate == layer.depths}
        for index, layer, candidate in vertices
    ]
    return report

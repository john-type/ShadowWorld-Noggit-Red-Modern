# This file is part of Noggit3, licensed under GNU General Public License (version 3).
"""Audit ROOT and native liquid dependencies of an isolated authored edit."""

from dataclasses import replace
from hashlib import sha256
from struct import pack, unpack, unpack_from

from . import depth, patches, shoreline, surfaces
from .formats import RASTER_SIDE, SIDE, assemble_cells, float32


def _word(value):
    return unpack("<I", pack("<f", value))[0]


def _relative_for_height(base, requested):
    relative = float32(requested - base)
    return relative, float32(base + relative)


def _terrain_delta(before, after):
    records = []
    for chunk_index, (source, proposed) in enumerate(zip(before.terrain, after.terrain, strict=True)):
        for index, (old, new) in enumerate(zip(source, proposed, strict=True)):
            if _word(old) == _word(new):
                continue
            cx, cy = chunk_index % 16, chunk_index // 16
            row, column = divmod(index, 17)
            center = int(column >= 9)
            x = 16 * cx + 2 * (column - 9 * center) + center
            y = 16 * cy + 2 * row + center
            wire = None
            if before.terrain_encoding is not None:
                base, offsets = before.terrain_encoding[chunk_index]
                archived = unpack_from("<f", offsets, index * 4)[0]
                relative, reconstructed = _relative_for_height(base, new)
                wire = {"base": base, "base_word": _word(base), "old_relative_word": _word(archived),
                        "proposed_relative_word": _word(relative), "proposed_reconstructed_height": reconstructed,
                        "old_word_reconstructs_stock": _word(float32(base + archived)) == _word(old),
                        "proposed_word_is_exact": _word(reconstructed) == _word(new)}
            records.append({"root_half_grid": (x, y), "mcnk": (cx, cy), "vertex": index,
                            "center": bool(center), "old_height": old, "new_height": new,
                            "native_encoding": wire})
    return records


def _cell_in_window(tile, point):
    x, y = point
    dx, nx = divmod(x - 2, SIDE)
    dy, ny = divmod(y - 2, SIDE)
    return (tile.x + dx, tile.y + dy), (nx, ny)


def _candidate_depth_interval(before, after, x, y, water):
    if before is None or after is None or before.terrain_encoding is None or water is None:
        return None
    chunk = (y // 8) * 16 + x // 8
    base, offsets = before.terrain_encoding[chunk]
    vertex = (y % 8) * 17 + x % 8
    relatives = []
    for step in (0, 1, 17, 18, 9):
        at = vertex + step
        source = before.terrain[chunk][at]
        requested = after.terrain[chunk][at]
        if _word(source) == _word(requested):
            relatives.append(unpack_from("<f", offsets, at * 4)[0])
        else:
            relative, reconstructed = _relative_for_height(base, requested)
            if _word(reconstructed) != _word(requested):
                return None
            relatives.append(relative)
    lower, upper = surfaces.mcvt_depth_interval(base, relatives, water)
    possible_words = [shoreline.half_word(min(value, shoreline.SATURATED_DISTANCE)) for value in (lower, upper)]
    return {"limits": (lower, upper), "possible_words": possible_words,
            "unique_binary16_word": possible_words[0] if possible_words[0] == possible_words[1] else None}


def _window_audit(before, after, before_neighbors, after_neighbors):
    old_active, _, old_depth, old_known = surfaces._source_window(before, before_neighbors)
    new_active, _, new_depth, new_known = surfaces._source_window(after, after_neighbors)
    old_wet, old_seeds = shoreline._derived_window(before, before_neighbors)
    new_wet, new_seeds = shoreline._derived_window(after, after_neighbors)
    archived = before.masd
    old_words = [None if d is None else shoreline.half_word(d) for d in old_depth]
    new_words = [None if d is None else shoreline.half_word(d) for d in new_depth]
    depth_changes = []
    for i, (old, new) in enumerate(zip(old_words, new_words, strict=True)):
        if old == new:
            continue
        point = i % RASTER_SIDE, i // RASTER_SIDE
        owner, cell = _cell_in_window(before, point)
        old_owner = before_neighbors.get(owner)
        new_owner = after_neighbors.get(owner)
        depth_changes.append({"raster": point, "source_tile": owner, "source_cell": cell,
                              "stock_words": unpack("<4H", pack("<4e", *archived[i])) if archived else None,
                              "old_depth_word": old, "new_depth_word": new,
                              "old_wet_sign": old_wet[i], "new_wet_sign": new_wet[i],
                              "old_seed": point in old_seeds, "new_seed": point in new_seeds,
                              "old_mcvtrange": _candidate_depth_interval(old_owner, old_owner, *cell, old_active[i]),
                              "new_mcvtrange": _candidate_depth_interval(old_owner, new_owner, *cell, new_active[i])})
    compared = [(i, word) for i, word in enumerate(old_words) if word is not None] if archived else []
    stock_seeds = {(i % RASTER_SIDE, i // RASTER_SIDE) for i, d in enumerate(archived) if d.distance == 0}
    dense_changes = None
    if old_active == new_active and old_known == new_known:
        # The nearest-active extension has precisely the same input.
        dense_changes = 0
    return {"tile": (before.x, before.y), "native_masd_present": bool(archived),
            "known_owner_samples_before": sum(old_known), "known_owner_samples_after": sum(new_known),
            "stock_depth_compared": len(compared),
            "stock_depth_matches": sum(word == shoreline.half_word(archived[i].depth) for i, word in compared),
            "stock_seed_count": len(stock_seeds) if archived else None,
            "original_candidate_seed_count": len(old_seeds), "edited_candidate_seed_count": len(new_seeds),
            "stock_seeds_match_original_candidate": stock_seeds == old_seeds if archived and all(old_known) else None,
            "added_seeds": sorted(new_seeds - old_seeds), "removed_seeds": sorted(old_seeds - new_seeds),
            "wet_sign_changes": [(i % RASTER_SIDE, i // RASTER_SIDE)
                                 for i, (old, new) in enumerate(zip(old_wet, new_wet, strict=True)) if old != new],
            "changed_depth_samples": depth_changes,
            "changed_authored_surface_inputs": sum(old != new for old, new in zip(old_active, new_active, strict=True)),
            "changed_dense_surface_candidate_words": dense_changes}


def _regenerated_depth_dependencies(tile):
    vertices = {index: data for index, _, data in depth.candidate_vertex_depths(tile)}
    # Recompute MLLD and MH2O attributes from generated depth, never using
    # the archived arrays when an authored vertex candidate is available.
    layers = tuple(replace(layer, depths=vertices.get(index)) for index, layer in enumerate(tile.layers))
    candidate = replace(tile, cells=assemble_cells(layers), layers=layers)
    rasters = depth.candidate_mlld(candidate)
    return vertices, depth.candidate_mh2o_attributes(candidate), depth.encode_mlld(*rasters) if tile.cells else None


def _liquid_dependencies(before, after, before_neighbors, after_neighbors):
    old_vertices, old_attributes, old_mlld = _regenerated_depth_dependencies(before)
    new_vertices, new_attributes, new_mlld = _regenerated_depth_dependencies(after)
    stock_vertices = {index: layer.depths for index, layer in enumerate(before.layers) if layer.depths is not None}
    stock_mlld = before.lod_chunks.get("MLLD")
    original_patch = patches.generate_authored(before, before_neighbors, pbr=bool(before.patches))
    edited_patch = patches.generate_authored(after, after_neighbors, pbr=bool(before.patches))
    stock_replay = patches.generate(before, before_neighbors)["stock_layout_replay"]
    chunks = {tag: before.lod_chunks[tag] for tag in ("MASD", "MLLD", "MALP") if tag in before.lod_chunks}
    if "MH2O" in before.root_chunks:
        chunks["MH2O"] = before.root_chunks["MH2O"]
    return {"authored_geometry_unchanged": before.layers == after.layers,
            "mh2o_vertex_layers_compared": len(stock_vertices),
            "mh2o_vertex_bytes_compared": sum(map(len, stock_vertices.values())),
            "mh2o_vertex_depth_unchanged": old_vertices == new_vertices,
            "mh2o_vertex_depth_candidates_equal_stock": old_vertices == new_vertices == stock_vertices,
            "mh2o_attribute_records": len(before.attributes),
            "mh2o_attributes_unchanged": old_attributes == new_attributes,
            "mh2o_attribute_candidates_equal_stock": old_attributes == new_attributes == before.attributes,
            "mlld_unchanged": old_mlld == new_mlld,
            "mlld_candidates_equal_stock": old_mlld == new_mlld == stock_mlld,
            "malp_candidate_unchanged": original_patch == edited_patch,
            "malp_archive_replay_status": stock_replay["status"],
            "malp_candidate_generates_native_records": False,
            "archive_chunks": {tag: {"bytes": len(data), "sha256": sha256(data).hexdigest()}
                               for tag, data in chunks.items()}}


def audit_liquid(before, after, before_neighbors, after_neighbors):
    """Audit an authored edit against its authenticated stock neighborhood."""
    local = before.x, before.y
    if local != (after.x, after.y):
        raise ValueError("The authored edit must have the same tile as its native reference")
    old_tiles = {**before_neighbors, local: before}
    new_tiles = {**after_neighbors, local: after}
    windows = sorted((x, y) for x in range(max(0, local[0] - 1), min(63, local[0] + 1) + 1)
                     for y in range(max(0, local[1] - 1), min(63, local[1] + 1) + 1))
    return {"tile": local, "terrain_changes": _terrain_delta(before, after),
            "missing_window_owners": [key for key in windows if key not in old_tiles or key not in new_tiles],
            "masd_windows": [_window_audit(old_tiles[key], new_tiles[key], old_tiles, new_tiles)
                             for key in windows if key in old_tiles and key in new_tiles and old_tiles[key].masd],
            "liquid_dependencies": _liquid_dependencies(before, after, old_tiles, new_tiles)}

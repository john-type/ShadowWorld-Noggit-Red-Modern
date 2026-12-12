# This file is part of Noggit3, licensed under GNU General Public License (version 3).
"""Build isolated liquid hypotheses from authored terrain and layer geometry."""

from collections import defaultdict
from dataclasses import replace
from math import isfinite
from struct import pack

from . import depth, patches, shoreline, surfaces
from .formats import SIDE, assemble_cells, float32

GRID = 2 * SIDE
PBR_TYPES = frozenset((1240, 1250, 1288, 1297, 1319, 1324, 1325))


def _fields(record, required, optional=()):
    if not isinstance(record, dict) or not set(required) <= record.keys() <= set(required) | set(optional):
        raise ValueError(f"Expected fields {required} with optional fields {optional}")


def _integer(value, low, high, field):
    if type(value) is not int or not low <= value <= high:
        raise ValueError(f"Invalid {field}: expected an integer in [{low}, {high}]")
    return value


def _height(value):
    if type(value) not in (int, float):
        raise ValueError("Height must be finite")
    try:
        if isfinite(value):
            return float32(value)
    except OverflowError as error:
        raise ValueError("Height must fit in binary32") from error
    raise ValueError("Height must be finite")


def _coordinates(record, tiles):
    tile = record["tile"]
    if not isinstance(tile, list) or len(tile) != 2:
        raise ValueError("Tile must be a list of two coordinates")
    key = tuple(_integer(axis, 0, 63, "tile coordinate") for axis in tile)
    if key not in tiles:
        raise ValueError(f"Tile {key} is missing from the authenticated input")
    return key


def _owners(coordinate, size, count):
    owner, local = divmod(coordinate, size)
    if local == 0 and owner > 0:
        yield owner - 1, size
    if owner < count:
        yield owner, local


def _terrain_edits(tiles, records, expected_tiles):
    edits = {}
    for record in records:
        _fields(record, ("tile", "x", "y", "height"))
        tx, ty = _coordinates(record, tiles)
        x = _integer(record["x"], 0, GRID, "ROOT x")
        y = _integer(record["y"], 0, GRID, "ROOT y")
        if x % 2 != y % 2:
            raise ValueError("ROOT coordinates must identify a corner or center sample")
        key = tx * GRID + x, ty * GRID + y
        value = _height(record["height"])
        if key in edits and pack("<f", edits[key]) != pack("<f", value):
            raise ValueError(f"Conflicting terrain heights for shared ROOT sample {key}")
        edits[key] = value

    changes = defaultdict(dict)
    for (x, y), value in edits.items():
        for ty, tile_y in _owners(y, GRID, 64):
            for tx, tile_x in _owners(x, GRID, 64):
                key = tx, ty
                if key not in tiles:
                    if key in expected_tiles:
                        raise ValueError(f"Shared ROOT sample {(x, y)} requires missing tile {key}")
                    continue
                for cy, chunk_y in _owners(tile_y, 16, 16):
                    for cx, chunk_x in _owners(tile_x, 16, 16):
                        sample = chunk_y // 2 * 17 + chunk_x // 2 + (9 if chunk_y % 2 else 0)
                        changes[key][cy * 16 + cx, sample] = value
    return changes


def _layer_edits(tiles, records):
    changes = defaultdict(dict)
    for record in records:
        _fields(record, ("tile", "layer"), ("mask", "height_delta", "heights"))
        key = _coordinates(record, tiles)
        layers = tiles[key].layers
        index = _integer(record["layer"], 0, len(layers) - 1, "ROOT layer index")
        if index in changes[key]:
            raise ValueError(f"Duplicate edit for layer {index} of tile {key}")
        layer = layers[index]
        fields = {}
        if "mask" in record:
            fields["mask"] = _integer(record["mask"], 0, (1 << (layer.width * layer.height)) - 1, "liquid mask")
        if "heights" in record and "height_delta" in record:
            raise ValueError("Specify either absolute liquid heights or a height delta")
        if "heights" in record:
            heights = record["heights"]
            if not isinstance(heights, list) or len(heights) != (layer.width + 1) * (layer.height + 1):
                raise ValueError("Incorrect number of liquid vertices")
            fields["heights"] = tuple(_height(value) for value in heights)
        if "height_delta" in record:
            if layer.heights is None:
                raise ValueError("Cannot shift a layer with unknown heights")
            delta = _height(record["height_delta"])
            fields["heights"] = tuple(_height(value + delta) for value in layer.heights)
        if "heights" in fields:
            fields["minimum"], fields["maximum"] = min(fields["heights"]), max(fields["heights"])
        if not fields:
            raise ValueError("A layer edit must change its mask or heights")
        changes[key][index] = replace(layer, **fields)
    return changes


def apply_edits(tiles, spec, *, expected_tiles=None):
    """Apply a versioned sidecar to new in-memory tiles. A seam needs every owner."""
    _fields(spec, ("formatVersion",), ("terrain", "liquids"))
    if type(spec["formatVersion"]) is not int or spec["formatVersion"] != 1:
        raise ValueError("Expected terrain and liquid edit sidecar version 1")
    terrain_records, layer_records = spec.get("terrain", []), spec.get("liquids", [])
    if not isinstance(terrain_records, list) or not isinstance(layer_records, list):
        raise ValueError("Terrain and liquid edits must be lists")
    terrain = _terrain_edits(tiles, terrain_records, tiles.keys() if expected_tiles is None else expected_tiles)
    liquids = _layer_edits(tiles, layer_records)
    edited = dict(tiles)
    for key in terrain.keys() | liquids.keys():
        original = tiles[key]
        chunks = list(original.terrain)
        changed_chunks = {}
        for (chunk, sample), height in terrain.get(key, {}).items():
            if chunk not in changed_chunks:
                changed_chunks[chunk] = list(chunks[chunk])
            changed_chunks[chunk][sample] = height
        for chunk, samples in changed_chunks.items():
            chunks[chunk] = tuple(samples)
        layer_changes = liquids.get(key, {})
        layers = tuple(layer_changes.get(index, layer) for index, layer in enumerate(original.layers))
        edited[key] = replace(original, terrain=tuple(chunks), layers=layers, cells=assemble_cells(layers))
    return edited


def _authored_tile(tile):
    layers = tuple(replace(layer, depths=None) for layer in tile.layers)
    return replace(tile, root_chunks={}, lod_chunks={}, layers=layers, cells=assemble_cells(layers),
                   attributes={}, masd=(), patches=(), legacy_mesh=(), depth=b"", visibility=b"", mlhd=(),
                   terrain_encoding=None)


def _supported(tile):
    return all(layer.type_id in PBR_TYPES and layer.vertex_format == 0 and layer.heights is not None
               for layer in tile.layers if layer.mask)


def _generate_depth(tile):
    records = [(index, layer, candidate) for index, layer, candidate in depth.candidate_vertex_depths(tile)
               if layer.mask and layer.type_id in PBR_TYPES]
    generated = {index: candidate for index, _, candidate in records}
    layers = tuple(replace(layer, depths=generated.get(index)) for index, layer in enumerate(tile.layers))
    source = replace(tile, layers=layers, cells=assemble_cells(layers))
    raster, visibility = depth.candidate_mlld(source)
    attributes = depth.candidate_mh2o_attributes(source)
    return {"status": "candidate", "mlld_hex": depth.encode_mlld(raster, visibility).hex() if tile.cells else None,
            "mlld_depth_hex": raster.hex(), "mlld_visible_cell_count": sum(visibility),
            "mh2o_attribute_records": [{"chunk": chunk, "payload_hex": pack("<QQ", *pair).hex()}
                                       for chunk, pair in sorted(attributes.items())],
            "mh2o_vertex_depth_records": [{"layer_index": index, "payload_hex": candidate.hex()}
                                          for index, candidate in generated.items()]}


def generate_authored(tile, neighbors):
    """Derive candidates without consulting any archived depth or LOD fields."""
    current = _authored_tile(tile)
    authored = {key: _authored_tile(neighbor) for key, neighbor in neighbors.items()
                if abs(key[0] - tile.x) <= 1 and abs(key[1] - tile.y) <= 1 and key != (tile.x, tile.y)}
    authored[tile.x, tile.y] = current
    supported = _supported(current)
    pbr = bool(current.cells) and supported
    supported_neighbors = {key: neighbor for key, neighbor in authored.items() if _supported(neighbor)}
    return {
        "input": "authored_root_terrain_and_layers",
        "ready_for_native_write": False,
        "neighbor_profiles_unverified": sorted(authored.keys() - supported_neighbors.keys() - {(tile.x, tile.y)}),
        "depth": (_generate_depth(current) if supported else {"status": "unsupported_liquid_profile"}),
        "shoreline": shoreline.generate(current, authored, pbr=pbr),
        "surface": surfaces.generate(current, authored, pbr=pbr),
        "patches": patches.generate_authored(current, supported_neighbors, pbr=pbr),
    }

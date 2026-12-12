"""Compare overlapping native MASD windows and shared authored water vertices."""

from struct import unpack_from

from .formats import RASTER_SIDE, SIDE

CHANNELS = ("distance", "direction", "depth", "surface")
FORWARD_NEIGHBORS = ((1, 0), (0, 1), (1, 1), (1, -1))


def _overlap_indexes(tile, peer):
    ax, ay = (coordinate * SIDE - 2 for coordinate in tile)
    bx, by = (coordinate * SIDE - 2 for coordinate in peer)
    for y in range(max(ay, by), min(ay, by) + RASTER_SIDE):
        for x in range(max(ax, bx), min(ax, bx) + RASTER_SIDE):
            yield x, y, (y - ay) * RASTER_SIDE + x - ax, (y - by) * RASTER_SIDE + x - bx


def _raster_overlap(tile, peer):
    if not tile.masd or not peer.masd:
        return None
    compared = 0
    matches = dict.fromkeys(CHANNELS, 0)
    first_differences = {}
    both = 0
    for x, y, a_index, b_index in _overlap_indexes((tile.x, tile.y), (peer.x, peer.y)):
        left = unpack_from("<4H", tile.lod_chunks["MASD"], 8 * a_index)
        right = unpack_from("<4H", peer.lod_chunks["MASD"], 8 * b_index)
        compared += 1
        both += left == right
        for channel, a, b in zip(CHANNELS, left, right):
            matches[channel] += a == b
            if a != b and channel not in first_differences:
                first_differences[channel] = {"world_cell": [x, y], "native_words": [a, b]}
    return {"samples": compared, "channels_matching_bits": matches, "complete_matches": both,
            "first_differences": first_differences}


def _root_overlap(tile, peer, dx, dy):
    def indexes(direction, along):
        x = SIDE - 1 if direction[0] > 0 else 0 if direction[0] < 0 else along
        y = SIDE - 1 if direction[1] > 0 else 0 if direction[1] < 0 else along
        if all(direction):
            corners = (int(direction[0] > 0) + 2 * int(direction[1] > 0),)
        elif direction[0]:
            col = int(direction[0] > 0)
            corners = col, col + 2
        else:
            row = 2 * int(direction[1] > 0)
            corners = row, row + 1
        return (x, y), corners

    def by_identity(layers):
        result = {}
        for layer in layers:
            key = layer.type_id, layer.selector
            result[key] = None if key in result else layer
        return result

    result = {"cell_pairs": 0, "both_authored": 0, "one_authored": 0, "matched_layer_keys": 0,
              "height_samples": 0, "height_matches": 0, "depth_samples": 0, "depth_matches": 0}
    for along in range(1 if dx and dy else SIDE):
        point, order = indexes((dx, dy), along)
        counterpart, peer_order = indexes((-dx, -dy), along)
        left = by_identity(tile.cells.get(point, ()))
        right = by_identity(peer.cells.get(counterpart, ()))
        result["cell_pairs"] += 1
        result["both_authored"] += bool(left and right)
        result["one_authored"] += bool(left) != bool(right)
        for key in left.keys() & right.keys():
            a, b = left[key], right[key]
            if a is None or b is None:
                continue
            result["matched_layer_keys"] += 1
            for field, label in (("heights", "height"), ("depths", "depth")):
                values, peer_values = getattr(a, field), getattr(b, field)
                if values is not None and peer_values is not None:
                    result[label + "_samples"] += len(order)
                    result[label + "_matches"] += sum(values[i] == peer_values[j] for i, j in zip(order, peer_order))
    return result


def analyze(tiles, selected):
    result = []
    for (x, y), tile in sorted(tiles.items()):
        for dx, dy in FORWARD_NEIGHBORS:
            key = x + dx, y + dy
            if (peer := tiles.get(key)) is None or ((x, y) not in selected and key not in selected):
                continue
            result.append({"tile": [x, y], "peer": list(key), "direction": [dx, dy],
                           "masd": _raster_overlap(tile, peer),
                           "mh2o": _root_overlap(tile, peer, dx, dy)})
    return result


def compare_candidates(rows):
    """Compare available candidate words while retaining window-local differences."""
    by_tile = {(row["x"], row["y"]): row for row in rows}
    fields = {"distance": ("shoreline", "distance_words"), "direction": ("shoreline", "direction_words"),
              "depth": ("surface", "depth_words"), "surface": ("surface", "height_words")}
    result = []
    for (x, y), tile in sorted(by_tile.items()):
        for dx, dy in FORWARD_NEIGHBORS:
            key = x + dx, y + dy
            if (peer := by_tile.get(key)) is None:
                continue
            indexes = tuple(_overlap_indexes((x, y), key))
            changes = {}
            for channel, (group, field) in fields.items():
                a, b = tile[group][field], peer[group][field]
                if not a or not b:
                    changes[channel] = {"status": "unavailable"}
                    continue
                compared, matching, first = 0, 0, None
                for sx, sy, ai, bi in indexes:
                    if a[ai] is None or b[bi] is None:
                        continue
                    compared += 1
                    matching += a[ai] == b[bi]
                    if a[ai] != b[bi] and first is None:
                        first = {"world_cell": [sx, sy], "candidate_words": [a[ai], b[bi]]}
                changes[channel] = {"compared": compared, "matching_bits": matching,
                                    "unknown": len(indexes) - compared, "first_difference": first}
            result.append({"tile": [x, y], "peer": list(key), "samples": len(indexes), "channels": changes})
    return result

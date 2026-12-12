"""Test Forever liquid reference analysis without storing any client assets in Git."""

import hashlib
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest


REPOSITORY = Path(__file__).resolve().parent.parent
TOOLS = REPOSITORY / "tools"
MANIFEST = REPOSITORY / "tests" / "fixtures" / "forever-liquid-reference-71037.json"
CLI = TOOLS / "inspect_forever_liquid.py"
sys.path.insert(0, str(TOOLS))
from forever_liquid_reference import coverage, depth, patches, seams, shoreline, surfaces
from forever_liquid_reference.edits import apply_edits, generate_authored
from forever_liquid_reference.formats import decode_tile, read_chunks


SIDE = 128
SAMPLES = SIDE * SIDE


def chunk(tag, payload):
    return struct.pack("<4sI", tag.encode("ascii")[::-1], len(payload)) + payload


MVER = chunk("MVER", struct.pack("<I", 18))


def mask_for(cells, width=SIDE, height=SIDE):
    wire = bytearray((width * height + 7) // 8)
    for x, y in cells:
        index = y * width + x
        wire[index // 8] |= 1 << (index % 8)
    return bytes(wire)


def layer(key, cells, surface=4.0, depths=None):
    samples = len(depths) if depths is not None else 81
    assert samples == 81
    return key, cells, surface, bytes([10] * samples) if depths is None else bytes(depths)


def mh2o(layers_by_chunk):
    table = bytearray(256 * 12)
    body = bytearray()
    for (cx, cy), layers in sorted(layers_by_chunk.items()):
        start = len(body)
        struct.pack_into("<3I", table, (cy * 16 + cx) * 12, len(table) + start, len(layers), 0)
        body.extend(bytes(24 * len(layers)))
        for index, (key, cells, surface, depths) in enumerate(layers):
            mask_offset = len(table) + len(body)
            body.extend(mask_for(cells, 8, 8))
            vertex_offset = len(table) + len(body)
            body.extend(struct.pack("<81f", *([surface] * 81)))
            body.extend(depths)
            struct.pack_into("<2H2f4B2I", body, start + 24 * index, *key, surface, surface,
                             0, 0, 8, 8, mask_offset, vertex_offset)
    return bytes(table + body)


def root_asset(layers_by_chunk=None):
    mcnks = bytearray()
    for index in range(256):
        header = bytearray(128)
        struct.pack_into("<3I", header, 0, 0x10000, index % 16, index // 16)
        mcnks.extend(chunk("MCNK", header + chunk("MCVT", bytes(145 * 4))))
    result = MVER + chunk("MHDR", bytes(64)) + bytes(mcnks)
    return result if layers_by_chunk is None else result + chunk("MH2O", mh2o(layers_by_chunk))


def liquid_patch(rectangle, key=(1240, 6017), low=4.0, high=4.0, tessellation=bytes(8)):
    row = bytearray(32)
    struct.pack_into("<4B2H", row, 0, *rectangle, *key)
    row[8:16] = tessellation
    struct.pack_into("<2f", row, 16, low, high)
    return bytes(row)


def literal_mlld(depth, visible):
    # A valid alternative carrier to a canonical compressed result.
    encoded_depth = struct.pack(">H", len(depth)) + depth
    encoded_visible = struct.pack(">H", len(visible)) + visible
    data = struct.pack("<I2HI", 7, len(encoded_depth), len(encoded_visible), 0)
    data += encoded_depth + encoded_visible
    return data + bytes((-len(data)) % 4)


def lod_asset(mlld=None, patches=None, masd=None):
    header = struct.pack("<I6f", 0, 0, 1, 0, 0, 1 if mlld is None else 4, -1 if mlld is None else 4)
    result = MVER + chunk("MLHD", header) + chunk("MLVH", bytes((129 * 129 + 128 * 128) * 4))
    if mlld is not None:
        result += chunk("MLLD", mlld)
    if patches is not None:
        result += chunk("MALP", patches)
    if masd is not None:
        result += chunk("MASD", masd)
    return result


def make_corpus(directory, pairs):
    def asset(name, fdid, payload):
        (directory / name).write_bytes(payload)
        return {"file": name, "fileDataID": fdid, "sha256": hashlib.sha256(payload).hexdigest()}

    main = bytearray(4096 * 8)
    maid = bytearray(4096 * 32)
    tiles = []
    for index, ((x, y), (root, lod)) in enumerate(sorted(pairs.items())):
        root_id = 1000 + 2 * index
        lod_id = root_id + 1
        struct.pack_into("<2I", main, (y * 64 + x) * 8, 1, 0)
        struct.pack_into("<8I", maid, (y * 64 + x) * 32, root_id, 0, 0, 0, lod_id, 0, 0, 0)
        tiles.append({
            "x": x, "y": y, "kinds": [],
            "root": asset(f"azeroth_{x}_{y}.adt", root_id, root),
            "lod": asset(f"azeroth_{x}_{y}_lod.adt", lod_id, lod),
        })
    wdt = MVER + chunk("MPHD", bytes(32)) + chunk("MAIN", main) + chunk("MAID", maid)
    manifest = {
        "formatVersion": 1, "product": "wowf", "build": "1.60.1.71037", "map": "Azeroth",
        "wdt": asset("azeroth.wdt", 999, wdt), "tiles": tiles,
    }
    path = directory / "manifest.json"
    path.write_text(json.dumps(manifest), encoding="utf-8")
    return path


WATER = (1240, 6017)
SECOND_WATER = (1240, 20303)


def single_cell_layer(x, y, key=WATER, surface=4.0, corners=(1, 7, 13, 21)):
    cx, local_x = divmod(x, 8)
    cy, local_y = divmod(y, 8)
    values = bytearray(81)
    nw = local_y * 9 + local_x
    for index, value in zip((nw, nw + 1, nw + 9, nw + 10), corners, strict=True):
        values[index] = value
    return (cx, cy), layer(key, {(local_x, local_y)}, surface, values)


class WireAndDepthTests(unittest.TestCase):
    def test_authored_layer_order_and_exact_vertices(self):
        layers = {(0, 0): [
            layer(WATER, {(2, 3)}, depths=range(81)),
            layer(SECOND_WATER, {(2, 3), (4, 5)}, 9.0, [201] * 81),
        ]}
        values = bytes(SAMPLES)
        visibility = mask_for({(2, 3), (4, 5)})
        tile = decode_tile(31, 26, root_asset(layers), lod_asset(literal_mlld(values, visibility)))
        first, second = tile.cells[(2, 3)]
        self.assertEqual((first.type_id, first.selector, second.type_id, second.selector),
                         (*WATER, *SECOND_WATER))
        self.assertEqual(first.heights, (4.0,) * 4)
        self.assertEqual(first.depths, (29, 30, 38, 39))
        self.assertEqual(second.heights, (9.0,) * 4)
        self.assertEqual(second.depths, (201,) * 4)
        self.assertEqual(tile.terrain_cell(2, 3), (0.0,) * 5)
        self.assertEqual(set(tile.cells), {(2, 3), (4, 5)})
        candidate_depth, candidate_visibility = depth.candidate_mlld(tile)
        self.assertEqual(candidate_depth[3 * SIDE + 2], 34)
        self.assertEqual(candidate_depth[5 * SIDE + 4], 201)
        self.assertEqual(sum(candidate_visibility), 2)

    def test_depth_apron_uses_outward_samples_and_preserves_visible_zero(self):
        expected = {(48, 45): 10, (0, 43): 7, (127, 42): 14, (51, 0): 4, (50, 127): 17,
                    (0, 0): 1, (127, 0): 7, (0, 127): 13, (127, 127): 21, (23, 64): 0}
        layers = {}
        for x, y in expected:
            corners = (0, 0, 0, 0) if (x, y) == (23, 64) else (1, 7, 13, 21)
            coordinates, value = single_cell_layer(x, y, corners=corners)
            layers.setdefault(coordinates, []).append(value)
        values = bytearray(SAMPLES)
        for (x, y), value in expected.items():
            values[y * SIDE + x] = value
        visible = mask_for(expected)
        tile = decode_tile(1, 2, root_asset(layers), lod_asset(literal_mlld(bytes(values), visible)))
        generated_depth, generated_visible = depth.candidate_mlld(tile)
        self.assertEqual(generated_depth, values)
        self.assertEqual({(index % SIDE, index // SIDE) for index, value in enumerate(generated_visible) if value},
                         set(expected))
        report = depth.analyze(tile, {})
        self.assertEqual(report["depth_mismatches"], 0)
        self.assertEqual(report["visibility_mismatches"], 0)
        self.assertFalse(report["raw_mlld_equal"])

    def test_native_run_encoding_and_strict_lengths(self):
        self.assertEqual(depth.encode_rle(b"ZAABCD"), b"\x00\x01Z\x80\x02A\x00\x02BC\x00\x01D")
        values = b"\x07" * SAMPLES
        visible = b"\x01" * SAMPLES
        encoded = depth.encode_mlld(values, visible)
        self.assertEqual(depth.decode_mlld(encoded), (values, visible))
        self.assertEqual(struct.unpack("<I2HI", encoded[:12]), (7, 3, 3, 0))
        self.assertEqual(encoded[12:], b"\xc0\x00\x07\x88\x00\xff\x00\x00")
        with self.assertRaises(ValueError):
            depth.encode_mlld(values[:-1], visible)
        with self.assertRaises(ValueError):
            depth.encode_mlld(values, visible[:-1] + b"\x02")
        with self.assertRaises(ValueError):
            depth.decode_mlld(encoded[:-1] + b"\x01")

    def test_mlld_encoding_three_reads_raw_visibility(self):
        cells = {(0, 0), (7, 0), (8, 1), (127, 127)}
        expected_depth = b"\x0f" * SAMPLES
        depth_stream = depth.encode_rle(expected_depth)

        def packet(bits):
            result = struct.pack("<I2HI", 3, len(depth_stream), len(bits), 0) + depth_stream + bits
            return result + bytes((-len(result)) % 4)

        stock_depth, stock_visible = depth.decode_mlld(packet(mask_for(cells)))
        self.assertEqual(stock_depth, expected_depth)
        self.assertEqual({(i % SIDE, i // SIDE) for i, bit in enumerate(stock_visible) if bit}, cells)
        with self.assertRaisesRegex(ValueError, "raw MLLD visibility"):
            depth.decode_mlld(packet(mask_for(cells)[:-1]))

        bytes_with_no_runs = bytes(range(256)) * 8
        visible = bytes((byte >> bit) & 1 for byte in bytes_with_no_runs for bit in range(8))
        self.assertEqual(depth.encode_mlld(expected_depth, visible), packet(bytes_with_no_runs))

    def test_truncated_chunk_and_mh2o_table_fail_closed(self):
        with self.assertRaises(ValueError):
            read_chunks(chunk("MLLD", b"short")[:-1])
        with self.assertRaises(ValueError):
            decode_tile(1, 2, root_asset() + chunk("MH2O", bytes(16)), lod_asset())

    def test_unknown_liquid_layout_does_not_invent_samples(self):
        key = (1240, 65530)
        root = root_asset({(0, 0): [layer(key, {(0, 0)}, depths=range(81))]})
        unknown = decode_tile(1, 2, root, lod_asset())
        self.assertIsNone(unknown.cells[(0, 0)][0].depths)
        self.assertIsNone(unknown.cells[(0, 0)][0].heights)
        with self.assertRaises(ValueError):
            depth.candidate_mlld(unknown)
        self.assertNotIn("mlld_hex", depth.generate(unknown, {}))
        recognized = decode_tile(1, 2, root, lod_asset(), {key: 0})
        self.assertEqual(recognized.cells[(0, 0)][0].depths, (0, 1, 9, 10))

    def test_authored_attribute_masks_remain_separate_from_candidate_depth(self):
        sample_depths = bytearray(81)
        sample_depths[0] = sample_depths[2] = 255
        payload = bytearray(mh2o({(0, 0): [layer((1250, 42), {(0, 0), (2, 0)}, 0.0, sample_depths)]}))
        struct.pack_into("<I", payload, 8, len(payload))
        payload.extend(struct.pack("<2Q", 0b011, 0b001))
        tile = decode_tile(1, 2, root_asset() + chunk("MH2O", payload), lod_asset())
        self.assertEqual(tile.attributes, {(0, 0): (0b011, 0b001)})
        masks = depth.analyze(tile, {})["attributes"]
        self.assertEqual(masks["bits_outside_coverage"], 1)
        self.assertEqual((masks["fishable_mismatches"], masks["fatigue_mismatches"]), (2, 1))
        self.assertEqual((masks["status"], masks["record_mismatches"]), ("mismatch", 1))
        self.assertEqual(depth.candidate_mh2o_attributes(tile), {(0, 0): (0b101, 0b101)})
        self.assertEqual(depth.generate(tile, {})["mh2o_attribute_records"],
                         [{"chunk": (0, 0), "payload_hex": "05000000000000000500000000000000"}])

    def test_omitted_attributes_for_a_fully_fishable_and_deep_chunk(self):
        cells = {(x, y) for y in range(8) for x in range(8)}
        root = root_asset({(0, 0): [layer((1250, 42), cells, 0.0, [255] * 81)]})
        tile = decode_tile(1, 2, root, lod_asset())
        self.assertEqual(depth.candidate_mh2o_attributes(tile), {})
        masks = depth.analyze(tile, {})["attributes"]
        self.assertEqual(masks["wet_chunks_without_attributes"], 1)
        self.assertEqual(masks["status"], "matched")


class ShorelineTests(unittest.TestCase):
    def test_added_seed_candidate_refuses_ambiguous_or_unverified_stock(self):
        cells = {(x, y): (SimpleNamespace(heights=(0.0,) * 4),)
                 for x in range(63, 66) for y in range(63, 66)}
        neighbors = {(10 + dx, 10 + dy): SimpleNamespace(cells={})
                     for dx in (-1, 0, 1) for dy in (-1, 0, 1) if dx or dy}
        case = {"x": 10, "y": 10, "cells": cells, "lod_chunks": {"MALP": b""}}
        before = SimpleNamespace(**case, terrain_cell=lambda x, y: (-1.,) * 4 + (
            -1. if (x, y) == (64, 64) else 1.,))
        after = SimpleNamespace(**case, terrain_cell=lambda x, y: (-1.,) * 4 + (1.,))
        original = shoreline.generate(before, neighbors)
        before.masd = [(*struct.unpack("<2e", struct.pack("<2H", distance, direction)), 0., 0.)
                       for distance, direction in zip(original["distance_words"], original["direction_words"])]

        report = shoreline.compare_edit(before, after, neighbors, neighbors)
        self.assertEqual(report["status"], "model_disagreement")
        self.assertFalse(report["native_exact"])
        self.assertEqual(report["added_seed"], [66, 66])
        self.assertEqual(report["changes"], [])
        self.assertEqual(report["models"]["exact_euclidean_x_then_y"]["changed_labels"], 1)
        self.assertEqual(report["models"]["exact_euclidean_y_then_x"]["changed_predecessor_disagreements"], 1)
        self.assertGreater(report["models"]["jump_flood_tile_halves"]["changed_labels"], 1)

        missing = shoreline.compare_edit(before, after, {}, neighbors)
        self.assertEqual((missing["status"], missing["changes"]), ("incomplete_source_window", []))
        before.masd[0] = 0., 0., 0., 0.
        corrupt = shoreline.compare_edit(before, after, neighbors, neighbors)
        self.assertEqual((corrupt["status"], corrupt["changes"]), ("stock_reference_disagreement", []))

    def test_native_tie_witness_rejects_fixed_seed_order(self):
        seeds = {(0, 1), (2, 1)}
        nearest = shoreline.nearest_seeds(seeds, side=4)
        native = nearest.copy()
        native[1] = (2, 1)
        report = shoreline.seed_order_conflicts(seeds, native, nearest, side=4)
        self.assertEqual(report["native_exact_tie_samples"], 4)
        self.assertEqual(report["contradictory_seed_pairs"], 1)
        self.assertEqual(report["first_conflicts"], [{
            "first_raster": (1, 0), "first_choice": (2, 1),
            "second_raster": (1, 1), "second_choice": (0, 1),
        }])
        self.assertEqual(shoreline.seed_order_conflicts(seeds, nearest, nearest, side=4)["contradictory_seed_pairs"], 0)

    def test_jump_flood_explicit_variants_and_invalid_stencil(self):
        seeds = {(1, 1)}
        for score in ("squared", "binary16_distance", "rounded_incumbent"):
            labels = shoreline.jump_flood(seeds, side=4, steps=(2, 1, 1), score=score,
                                          ties="y_then_x", edge="clamp", last_neighbors="horizontal")
            self.assertEqual(labels, [(1, 1)] * 16)
        with self.assertRaises(ValueError):
            shoreline.jump_flood(seeds, side=4, last_neighbors="invalid")

    def test_nearest_ties_and_candidate_algorithms(self):
        seeds = {(2, 0), (0, 2)}
        from_x = shoreline.nearest_seeds(seeds, side=4)
        from_y = shoreline.nearest_seeds(seeds, side=4, ties="y_then_x")
        self.assertEqual(from_x[0], (0, 2))
        self.assertEqual(from_y[0], (2, 0))
        self.assertEqual(from_x[2], (2, 0))
        self.assertEqual(from_x[8], (0, 2))
        self.assertEqual(shoreline.vector_sweep(seeds, side=4), from_x)
        flooded = shoreline.jump_flood(seeds, side=4)
        self.assertEqual(flooded[2], (2, 0))
        self.assertEqual(flooded[8], (0, 2))
        self.assertTrue(all(seed in seeds for seed in flooded))
        self.assertNotEqual(flooded[11], from_x[11])
        self.assertEqual(shoreline.nearest_seeds(set(), side=4), [None] * 16)
        with self.assertRaises(ValueError):
            shoreline.nearest_seeds({(4, 0)}, side=4)

    def test_corner_and_center_sign_predicate(self):
        self.assertEqual(shoreline.cell_seed((-1, -1, -1, -1, 1), 0), (True, True))
        self.assertEqual(shoreline.cell_seed((-1, -1, -1, -1, -1), 0), (True, False))
        self.assertEqual(shoreline.cell_seed((1, 1, 1, 1, -1), 0), (False, False))
        self.assertEqual(shoreline.cell_seed((-1, -1, -1, -1, 1), None), (False, False))
        self.assertEqual(shoreline.half_word(1.5), 0x3E00)
        self.assertEqual(shoreline.half_word(-0.0), 0x8000)

    def test_generated_shoreline_uses_terrain_and_marks_missing_apron_unknown(self):
        tile = SimpleNamespace(x=10, y=10, cells={(0, 0): (SimpleNamespace(heights=(0.0,) * 4),)},
                               terrain_cell=lambda x, y: (-1, -1, -1, -1, 1),
                               masd=[(25.0, 1.0, 7.0, 0.0)] * (132 * 132))
        no_neighbors = shoreline.generate(tile, {})
        self.assertEqual(no_neighbors["seed_count"], 1)
        self.assertEqual(no_neighbors["unknown_source_cells"], 132 ** 2 - 128 ** 2)
        self.assertIsNone(no_neighbors["distance_words"][0])
        self.assertIsNone(no_neighbors["direction_words"][0])
        seed = 2 * 132 + 2
        self.assertEqual(no_neighbors["distance_words"][seed], 0)
        self.assertEqual(no_neighbors["direction_words"][seed], 0)
        self.assertEqual(no_neighbors["distance_words"][seed + 1], 0xBC00)
        self.assertEqual(no_neighbors["direction_words"][seed + 1], shoreline.half_word(-math.pi / 2))
        tile.masd = []
        self.assertEqual(shoreline.generate(tile, {}), no_neighbors)
        east = SimpleNamespace(x=11, y=10, cells={})
        with_east = shoreline.generate(tile, {(11, 10): east})
        self.assertEqual(with_east["unknown_source_cells"], no_neighbors["unknown_source_cells"] - 256)
        self.assertIsNotNone(with_east["distance_words"][2 * 132 + 130])
        self.assertIsNone(with_east["distance_words"][0])

    def test_seedless_complete_ocean_and_calibrated_direction(self):
        water = (SimpleNamespace(heights=(0.0,) * 4),)
        cells = {(x, y): water for y in range(SIDE) for x in range(SIDE)}
        tile = SimpleNamespace(x=10, y=10, cells=cells, terrain_cell=lambda x, y: (-1,) * 5)
        neighbors = {(10 + dx, 10 + dy): tile
                     for dy in (-1, 0, 1) for dx in (-1, 0, 1) if dx or dy}
        complete = shoreline.generate(tile, neighbors)
        self.assertTrue(complete["complete_source_window"])
        self.assertEqual(complete["seed_count"], 0)
        self.assertEqual(set(complete["distance_words"]), {0x7BFF})
        self.assertEqual(set(complete["direction_words"]), {0})
        partial = shoreline.generate(tile, {})
        self.assertFalse(partial["complete_source_window"])
        self.assertEqual(set(partial["distance_words"]), {None})
        self.assertEqual(set(partial["direction_words"]), {None})
        self.assertEqual(shoreline._encode_vector((16, 67), 111, 128, False)[1], 0xC048)


class PatchTests(unittest.TestCase):
    def test_tight_rectangle_coverage_and_native_output_gate(self):
        cells = {(0, 0), (1, 0)}
        data = liquid_patch((0, 0, 2, 1))
        tile = decode_tile(1, 2, root_asset({(0, 0): [layer(WATER, cells)]}),
                           lod_asset(literal_mlld(bytes(SAMPLES), mask_for(cells)), data, bytes(132 ** 2 * 8)))
        report = patches.analyze(tile, {})
        self.assertEqual(report["records"], 1)
        self.assertEqual(report["first_layer_cells"], 2)
        self.assertEqual(report["matched_surface_bounds"], 1)
        self.assertEqual(report["missing_cells"], 0)
        self.assertEqual(report["duplicate_cells"], 0)
        self.assertEqual(report["foreign_cells"], 0)
        self.assertTrue(report["candidate_exact_geometry"])
        generated = patches.generate(tile, {})
        self.assertEqual(generated["stock_layout_replay"]["payload_hex"], data.hex())
        self.assertFalse(generated["candidate"]["native_binary_available"])

    def test_non_slicing_partition_splits_authored_records_and_runs(self):
        center = {(1, 1)}
        arms = {(x, y) for x in range(3) for y in range(3)} - center
        root = root_asset({(0, 0): [layer(WATER, arms), layer(SECOND_WATER, center)]})
        wire = b"".join(liquid_patch(box) for box in
                        ((1, 2, 3, 3), (0, 0, 2, 1), (2, 0, 3, 2), (0, 1, 1, 3)))
        wire += liquid_patch((1, 1, 2, 2), SECOND_WATER)
        tile = decode_tile(1, 2, root, lod_asset(patches=wire))
        report = patches.analyze(tile, {})["subdivision"]
        self.assertFalse(report["native_slicing_partition"])
        self.assertEqual(report["unobstructed_same_identity_pair_merges"], [])
        evidence = report["source_primitives"]
        authored = evidence["first_active_mh2o_records"]
        self.assertEqual((authored["compared"], authored["split"]), (2, 1))
        self.assertEqual(authored["first_split"], [{"native_record": index, "example_cell": cell}
                                                  for index, cell in enumerate(((1, 2), (0, 0), (2, 0), (0, 1)))])
        self.assertFalse(evidence["first_active_cell_scan_matches_native_record_order"])
        for name in ("horizontal_runs", "vertical_runs", "chunk_bounded_horizontal_runs", "chunk_bounded_vertical_runs"):
            with self.subTest(name=name):
                self.assertEqual((evidence[name]["compared"], evidence[name]["split"]), (5, 2))

    def test_center_only_crossing_preserves_native_patch_replay(self):
        root = root_asset({(0, 0): [layer(WATER, {(0, 0)})]})
        wire = liquid_patch((0, 0, 1, 1), tessellation=bytes([7] * 8))
        tile = decode_tile(1, 2, root, lod_asset(patches=wire))
        where = tile.x, tile.y
        edited = apply_edits({where: tile}, {"formatVersion": 1,
                              "terrain": [{"tile": list(where), "x": 1, "y": 1, "height": 5.25}]})[where]
        self.assertEqual(tile.terrain_cell(0, 0), (0.0,) * 5)
        self.assertEqual(edited.terrain_cell(0, 0), (0.0, 0.0, 0.0, 0.0, 5.25))
        self.assertEqual(patches.generate_authored(tile, {}, pbr=True), patches.generate_authored(edited, {}, pbr=True))
        self.assertEqual(patches.generate(edited, {})["stock_layout_replay"]["payload_hex"], wire.hex())

    def test_invalid_patch_bounds_and_non_finite_surface_fail_closed(self):
        root = root_asset({(0, 0): [layer(WATER, {(0, 0)})]})
        wet = literal_mlld(bytes(SAMPLES), mask_for({(0, 0)}))
        for invalid in (liquid_patch((0, 0, 0, 1)), liquid_patch((0, 0, 1, 1), low=math.nan)):
            with self.subTest(invalid=invalid.hex()), self.assertRaises(ValueError):
                decode_tile(1, 2, root, lod_asset(wet, invalid, bytes(132 ** 2 * 8)))

    def test_overlapping_identities_remain_experimental(self):
        root = root_asset({(0, 0): [layer(WATER, {(0, 0), (2, 0)}),
                                      layer(SECOND_WATER, {(1, 0)})]})
        stock = liquid_patch((0, 0, 3, 1)) + liquid_patch((1, 0, 2, 1), SECOND_WATER)
        visible = literal_mlld(bytes(SAMPLES), mask_for({(0, 0), (1, 0), (2, 0)}))
        tile = decode_tile(1, 2, root, lod_asset(visible, stock, bytes(132 ** 2 * 8)))
        report = patches.analyze(tile, {})
        self.assertEqual((report["missing_cells"], report["foreign_cells"], report["rectangle_overlaps"]), (0, 1, 1))
        self.assertIsNone(report["subdivision"]["source_primitives"])
        self.assertFalse(report["candidate_exact_geometry"])
        generated = patches.generate(tile, {})
        self.assertNotIn("payload_hex", generated["stock_layout_replay"])
        self.assertFalse(generated["candidate"]["native_binary_available"])
        self.assertEqual({record["rectangle"] for record in generated["candidate"]["records"]},
                         {(0, 0, 1, 1), (1, 0, 2, 1), (2, 0, 3, 1)})
        self.assertTrue(all(record["tessellation"] is None for record in generated["candidate"]["records"]))

    def test_adjacent_tessellation_slots_are_compared_not_synthesized(self):
        west_root = root_asset({(15, 1): [layer(WATER, {(7, 0)})]})
        east_root = root_asset({(0, 1): [layer(WATER, {(0, 0)})]})
        west_patch = liquid_patch((127, 8, 128, 9), tessellation=bytes([0, 6, 0, 0, 0, 0, 0, 0]))
        east_patch = liquid_patch((0, 8, 1, 9), tessellation=bytes([0, 0, 0, 5, 0, 0, 0, 0]))
        west = decode_tile(1, 2, west_root, lod_asset(patches=west_patch))
        east = decode_tile(2, 2, east_root, lod_asset(patches=east_patch))
        report = patches.analyze(west, {(2, 2): east})["seam_tessellation"]
        self.assertEqual((report["compared"], report["matched"], report["same_liquid"]), (1, 0, 1))
        self.assertEqual(report["differences"][0]["levels"], (6, 5))


def run_cli(*arguments):
    return subprocess.run([sys.executable, "-B", str(CLI), *map(str, arguments)],
                          capture_output=True, text=True)


class TerrainCoverageTests(unittest.TestCase):
    def test_center_datum_disagreement_uses_conservative_corner_range(self):
        points = [(0, 0), (4, 0), (0, 2), (4, 2)]
        faces = [(0, 1, 2), (1, 3, 2)]
        water = {(0, 0): (10, 9, 10, 10), (1, 0): (10, 9, 7, 12)}
        report, _ = coverage._centers(faces, points, [11] * 4, water)
        self.assertEqual(report["only_root_below_liquid"], 2)
        self.assertEqual(report["opposite_sides_of_corner_height_range"], 1)
        self.assertEqual(report["datum_disagreements_within_corner_height_range"], 1)
        self.assertEqual(report["datum_disagreements_at_constant_height"], 1)


class SurfaceAndSeamTests(unittest.TestCase):
    def test_candidate_seam_separates_unknown_and_disagreeing_words(self):
        west_depth, east_depth = [0] * (132 * 132), [0] * (132 * 132)
        west_depth[128] = None
        west_depth[129] = 0x3C00
        west, east = [
            {"x": x, "y": 26, "shoreline": {"distance_words": [], "direction_words": []},
             "surface": {"height_words": [], "depth_words": values}}
            for x, values in ((31, west_depth), (32, east_depth))
        ]
        edge, = seams.compare_candidates([west, east])
        self.assertEqual(edge["samples"], 528)
        self.assertEqual(edge["channels"]["direction"], {"status": "unavailable"})
        depth = edge["channels"]["depth"]
        self.assertEqual((depth["compared"], depth["matching_bits"], depth["unknown"]), (527, 526, 1))
        self.assertEqual(depth["first_difference"]["candidate_words"], [0x3C00, 0])

    def test_surface_candidate_uses_highest_active_layer_and_leaves_unknown_margin(self):
        root = root_asset({(0, 0): [layer(WATER, {(0, 0)}), layer(SECOND_WATER, {(0, 0)}, 9.0)]})
        raster = bytearray(132 ** 2 * 8)
        sample = 2 * 132 + 2
        struct.pack_into("<4e", raster, sample * 8, 0.0, 0.0, 9.0, 9.0)
        tile = decode_tile(1, 2, root, lod_asset(patches=liquid_patch((0, 0, 1, 1)), masd=raster))
        report = surfaces.analyze(tile, {})["highest_active_nw"]
        self.assertEqual((report["active_compared"], report["active_matches"]), (1, 1))
        generated = surfaces.generate(tile, {})
        self.assertEqual(generated["status"], "experimental")
        self.assertFalse(generated["complete_source_window"])
        self.assertEqual(generated["height_words"][sample], 0x4880)
        self.assertEqual(generated["height_words"][sample + 1], 0x4880)
        self.assertIsNone(generated["height_words"][0])
        self.assertEqual(generated["depth_words"][sample], 0x4880)
        self.assertEqual(generated["depth_words"][sample + 1], 0)
        self.assertIsNone(generated["depth_words"][0])

    def test_seam_reports_signed_zero_separately_from_authored_depth(self):
        west_chunk, west_layer = single_cell_layer(127, 0, corners=(11, 2, 13, 3))
        east_chunk, east_layer = single_cell_layer(0, 0, corners=(2, 17, 9, 21))
        west_root = root_asset({west_chunk: [west_layer]})
        east_root = root_asset({east_chunk: [east_layer]})
        raster = bytes(132 ** 2 * 8)
        negative_zero = b"\x00\x80" + raster[2:]
        west = decode_tile(1, 2, west_root, lod_asset(masd=raster))
        east = decode_tile(2, 2, east_root, lod_asset(masd=negative_zero))
        edge, = seams.analyze({(1, 2): west, (2, 2): east}, {(1, 2)})
        self.assertEqual(edge["direction"], [1, 0])
        self.assertEqual(edge["masd"]["samples"], 4 * 132)
        self.assertEqual(edge["masd"]["channels_matching_bits"]["distance"], 4 * 132 - 1)
        self.assertEqual(edge["masd"]["channels_matching_bits"]["surface"], 4 * 132)
        self.assertEqual(edge["masd"]["first_differences"]["distance"]["native_words"], [0, 0x8000])
        self.assertEqual(edge["mh2o"]["both_authored"], 1)
        self.assertEqual((edge["mh2o"]["height_samples"], edge["mh2o"]["height_matches"]), (2, 2))
        self.assertEqual((edge["mh2o"]["depth_samples"], edge["mh2o"]["depth_matches"]), (2, 1))


class CliTests(unittest.TestCase):
    def test_authentication_and_scratch_only_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            manifest = make_corpus(directory, {(1, 2): (root_asset(), lod_asset())})
            source_files = {path: path.read_bytes() for path in directory.iterdir()}
            report = directory / "analysis.json"
            result = run_cli("analyze", "--assets", directory, "--manifest", manifest,
                             "--tile", "1,2", "--json", report)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            analysis = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(analysis["mode"], "analysis")
            self.assertEqual([(tile["x"], tile["y"], tile["depth"]["status"]) for tile in analysis["tiles"]],
                             [(1, 2, "dry")])
            scratch = directory / "candidate.json"
            result = run_cli("generate", "--assets", directory, "--manifest", manifest,
                             "--tile", "1,2", "--output", scratch)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            generation = json.loads(scratch.read_text(encoding="utf-8"))
            self.assertEqual(generation["mode"], "generation")
            self.assertEqual(generation["publication"], "research-sidecar-only")
            previous = scratch.read_bytes()
            overwrite = run_cli("generate", "--assets", directory, "--manifest", manifest,
                                "--tile", "1,2", "--output", scratch)
            self.assertNotEqual(overwrite.returncode, 0)
            self.assertEqual(scratch.read_bytes(), previous)

            target = directory / "azeroth_1_2.adt"
            blocked = run_cli("generate", "--assets", directory, "--manifest", manifest,
                              "--tile", "1,2", "--output", target)
            self.assertNotEqual(blocked.returncode, 0, blocked.stdout + blocked.stderr)
            for path, content in source_files.items():
                self.assertEqual(path.read_bytes(), content)

            wrong_reference = json.loads(source_files[manifest])
            wrong_reference["tiles"][0]["root"]["fileDataID"] += 1
            manifest.write_text(json.dumps(wrong_reference), encoding="utf-8")
            rejected_fdid = run_cli("analyze", "--assets", directory, "--manifest", manifest, "--tile", "1,2")
            self.assertNotEqual(rejected_fdid.returncode, 0)
            self.assertRegex(rejected_fdid.stderr + rejected_fdid.stdout, r"MAID|fileDataID")
            manifest.write_bytes(source_files[manifest])

            target.write_bytes(source_files[target] + b"changed")
            refused = run_cli("analyze", "--assets", directory, "--manifest", manifest, "--tile", "1,2")
            self.assertNotEqual(refused.returncode, 0, refused.stdout + refused.stderr)
            self.assertRegex(refused.stderr.lower() + refused.stdout.lower(), r"sha-?256|hash|digest")


def edit_spec(terrain=(), liquids=()):
    return {"formatVersion": 1, "terrain": list(terrain), "liquids": list(liquids)}


def terrain_edit(tile, x, y, height):
    return {"tile": list(tile), "x": x, "y": y, "height": height}


class AuthoredEditTests(unittest.TestCase):
    def test_terrain_sculpt_and_explicit_mask_are_independent(self):
        key = (1, 2)
        source = decode_tile(*key, root_asset({(0, 0): [layer(WATER, {(0, 0), (1, 0)})]}), lod_asset())
        sculpt = terrain_edit(key, 3, 1, 7.0)
        raised = apply_edits({key: source}, edit_spec(terrain=[sculpt]))[key]
        self.assertEqual(raised.terrain_cell(1, 0), (0.0, 0.0, 0.0, 0.0, 7.0))
        self.assertEqual(set(raised.cells), {(0, 0), (1, 0)})
        self.assertEqual(source.terrain_cell(1, 0), (0.0,) * 5)
        self.assertEqual(source.layers[0].mask, 0b11)

        liquid = {"tile": list(key), "layer": 0, "height_delta": 2.5, "mask": 0b10}
        remasked = apply_edits({key: raised}, edit_spec(liquids=[liquid]))[key]
        self.assertEqual(set(remasked.cells), {(1, 0)})
        self.assertEqual(remasked.cells[(1, 0)][0].heights, (6.5,) * 4)
        self.assertEqual(remasked.terrain_cell(1, 0), raised.terrain_cell(1, 0))
        self.assertEqual(set(raised.cells), {(0, 0), (1, 0)})
        self.assertEqual(raised.cells[(1, 0)][0].heights, (4.0,) * 4)

    def test_shared_terrain_sample_updates_all_four_copies(self):
        west, east = (31, 26), (32, 26)
        tiles = {key: decode_tile(*key, root_asset(), lod_asset()) for key in (west, east)}
        spec = edit_spec(terrain=[terrain_edit(west, 256, 16, -3.0)])
        edited = apply_edits(tiles, spec, expected_tiles=set(tiles))
        self.assertEqual(edited[west].terrain_cell(127, 7)[3], -3.0)
        self.assertEqual(edited[west].terrain_cell(127, 8)[1], -3.0)
        self.assertEqual(edited[east].terrain_cell(0, 7)[2], -3.0)
        self.assertEqual(edited[east].terrain_cell(0, 8)[0], -3.0)
        self.assertEqual(edited[west].terrain_cell(126, 8), (0.0,) * 5)
        self.assertEqual(tiles[west].terrain_cell(127, 7), (0.0,) * 5)
        self.assertEqual(tiles[east].terrain_cell(0, 8), (0.0,) * 5)
        with self.assertRaises(ValueError):
            apply_edits({west: tiles[west]}, spec, expected_tiles=set(tiles))
        with self.assertRaises(ValueError):
            apply_edits(tiles, edit_spec(terrain=[
                terrain_edit(west, 256, 16, -3.0),
                terrain_edit(east, 0, 16, 2.0),
            ]))

    def test_sloped_layer_replacement_preserves_authored_layer_order(self):
        key = (1, 2)
        source = decode_tile(*key, root_asset({(0, 0): [
            layer(WATER, {(0, 0)}), layer(SECOND_WATER, {(0, 0)}, 9.0),
        ]}), lod_asset())
        slope = [4.0] * 81
        for index, height in ((0, 2.0), (1, 3.0), (9, 4.0), (10, 5.0)):
            slope[index] = height
        edited = apply_edits({key: source}, edit_spec(liquids=[
            {"tile": list(key), "layer": 0, "heights": slope},
            {"tile": list(key), "layer": 1, "height_delta": -1.0},
        ]))[key]
        first, upper = edited.cells[(0, 0)]
        self.assertEqual((first.type_id, first.selector), WATER)
        self.assertEqual((upper.type_id, upper.selector), SECOND_WATER)
        self.assertEqual(first.heights, (2.0, 3.0, 4.0, 5.0))
        self.assertEqual(upper.heights, (8.0,) * 4)
        self.assertEqual(source.cells[(0, 0)][0].heights, (4.0,) * 4)
        self.assertEqual(source.cells[(0, 0)][1].heights, (9.0,) * 4)

    def test_invalid_edits_refuse_out_of_range_or_nonfinite_values(self):
        key = (1, 2)
        source = decode_tile(*key, root_asset({(0, 0): [layer(WATER, {(0, 0)})]}), lod_asset())
        for edit in (terrain_edit(key, 0, 1, 2.0), terrain_edit(key, 257, 1, 2.0), terrain_edit(key, 0, 0, math.inf)):
            with self.subTest(edit=edit), self.assertRaises(ValueError):
                apply_edits({key: source}, edit_spec(terrain=[edit]))
        with self.assertRaises(ValueError):
            apply_edits({key: source}, edit_spec(liquids=[{"tile": list(key), "layer": 0, "mask": 1 << 64}]))

    def test_raising_and_lowering_the_shoreline_changes_seed_and_wet_depth(self):
        key = (1, 2)
        source = decode_tile(*key, root_asset({(0, 0): [layer(WATER, {(2, 3)})]}), lod_asset())
        raised = apply_edits({key: source}, edit_spec(terrain=[terrain_edit(key, 5, 7, 5.0)]))[key]
        settled = apply_edits({key: raised}, edit_spec(terrain=[terrain_edit(key, 5, 7, -2.0)]))[key]
        up = generate_authored(raised, {})
        down = generate_authored(settled, {})
        sample = 5 * 132 + 4
        self.assertEqual((up["shoreline"]["seed_count"], down["shoreline"]["seed_count"]), (1, 0))
        self.assertEqual((up["shoreline"]["distance_words"][sample], up["shoreline"]["direction_words"][sample]),
                         (0, 0))
        self.assertIsNone(down["shoreline"]["distance_words"][sample])
        self.assertEqual((up["surface"]["depth_words"][sample], down["surface"]["depth_words"][sample]),
                         (0, 0x4400))
        self.assertEqual(up["surface"]["height_words"][sample], down["surface"]["height_words"][sample])
        self.assertEqual(up["depth"]["mlld_visible_cell_count"], 1)
        self.assertEqual(down["depth"]["mlld_visible_cell_count"], 1)
        self.assertFalse(up["ready_for_native_write"])
        self.assertFalse(down["ready_for_native_write"])

    def test_submerged_height_edits_recompute_vertex_depth_and_mlld(self):
        key = (1, 2)
        source = decode_tile(*key, root_asset({(0, 0): [layer(WATER, {(2, 3)}, depths=bytes(81))]}), lod_asset())
        tile = apply_edits({key: source}, edit_spec(terrain=[
            terrain_edit(key, x, y, -2.0) for x, y in ((4, 6), (6, 6), (4, 8), (6, 8), (5, 7))
        ]))[key]
        generated = generate_authored(tile, {})
        self.assertEqual(generated["depth"]["mlld_visible_cell_count"], 1)
        record, = generated["depth"]["mh2o_vertex_depth_records"]
        self.assertEqual(record["layer_index"], 0)
        vertices = bytes.fromhex(record["payload_hex"])
        self.assertEqual([vertices[index] for index in (29, 30, 38, 39)], [54] * 4)
        mlld, visible = depth.decode_mlld(bytes.fromhex(generated["depth"]["mlld_hex"]))
        sample = 3 * SIDE + 2
        self.assertEqual((mlld[sample], visible[sample]), (54, 1))
        self.assertEqual(mlld.hex(), generated["depth"]["mlld_depth_hex"])
        self.assertEqual(generated["surface"]["depth_words"][5 * 132 + 4], 0x4600)
        self.assertEqual(source.cells[(2, 3)][0].depths, (0, 0, 0, 0))

    def test_generation_keeps_lower_sloped_depth_and_upper_surface_separate(self):
        key = (1, 2)
        source = decode_tile(*key, root_asset({(0, 0): [
            layer(WATER, {(2, 3)}), layer(SECOND_WATER, {(2, 3)}, 8.0),
        ]}), lod_asset())
        slope = [4.0] * 81
        for index, value in ((29, 2.0), (30, 3.0), (38, 4.0), (39, 5.0)):
            slope[index] = value
        tile = apply_edits({key: source}, edit_spec(liquids=[
            {"tile": list(key), "layer": 0, "heights": slope}
        ]))[key]
        generated = generate_authored(tile, {})
        first, second = generated["depth"]["mh2o_vertex_depth_records"]
        first_depths = bytes.fromhex(first["payload_hex"])
        self.assertEqual([first_depths[position] for position in (29, 30, 38, 39)], [18, 27, 36, 45])
        self.assertEqual(bytes.fromhex(second["payload_hex"])[29], 72)
        self.assertEqual(bytes.fromhex(generated["depth"]["mlld_depth_hex"])[3 * SIDE + 2], 31)
        self.assertEqual(generated["surface"]["height_words"][5 * 132 + 4], 0x4800)
        candidate = generated["patches"]["candidate"]
        record, = candidate["records"]
        self.assertEqual((record["rectangle"], record["liquid"], record["surface_bounds"]),
                         ((2, 3, 3, 4), WATER, (2.0, 5.0)))
        self.assertFalse(candidate["native_binary_available"])

    def test_cross_tile_shore_has_identical_generated_apron_words(self):
        pairs = {}
        west, east = (31, 26), (32, 26)
        for key, x in ((west, 127), (east, 0)):
            chunk_coordinate, liquid = single_cell_layer(x, 8)
            pairs[key] = root_asset({chunk_coordinate: [liquid]}), lod_asset()
        tiles = {key: decode_tile(*key, *assets) for key, assets in pairs.items()}
        spec = edit_spec(terrain=[terrain_edit(west, 256, 16, 7.0)])
        edited = apply_edits(tiles, spec, expected_tiles=set(tiles))
        generated_west = generate_authored(edited[west], edited)
        generated_east = generate_authored(edited[east], edited)
        self.assertEqual((generated_west["shoreline"]["seed_count"], generated_east["shoreline"]["seed_count"]), (2, 2))
        for col_west, col_east in ((129, 1), (130, 2)):
            for section, plane, word in (("shoreline", "distance_words", 0), ("shoreline", "direction_words", 0),
                                         ("surface", "height_words", 0x4400), ("surface", "depth_words", 0)):
                self.assertEqual(generated_west[section][plane][10 * 132 + col_west], word)
                self.assertEqual(generated_east[section][plane][10 * 132 + col_east], word)
        self.assertIsNone(generated_west["surface"]["height_words"][0])
        self.assertIsNone(generated_east["shoreline"]["distance_words"][0])

        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            manifest = make_corpus(directory, pairs)
            source_files = {path: path.read_bytes() for path in directory.iterdir()}
            changes = directory / "edits.json"
            changes.write_text(json.dumps(spec), encoding="utf-8")
            output = directory / "candidate.json"
            result = run_cli("generate", "--assets", directory, "--manifest", manifest,
                             "--edits", changes, "--output", output)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            report = json.loads(output.read_text(encoding="utf-8"))
            self.assertEqual(report["input"], "authored_root_terrain_and_layers")
            self.assertEqual(report["edited_tiles"], [list(west), list(east)])
            self.assertEqual({(row["x"], row["y"]) for row in report["tiles"]}, {west, east})
            self.assertTrue(all(not row["ready_for_native_write"] for row in report["tiles"]))

            partial = json.loads(source_files[manifest])
            partial["tiles"] = [row for row in partial["tiles"] if (row["x"], row["y"]) == west]
            partial_manifest = directory / "partial.json"
            partial_manifest.write_text(json.dumps(partial), encoding="utf-8")
            blocked_output = directory / "blocked.json"
            blocked = run_cli("generate", "--assets", directory, "--manifest", partial_manifest,
                              "--edits", changes, "--output", blocked_output)
            self.assertNotEqual(blocked.returncode, 0)
            self.assertIn("missing tile (32, 26)", blocked.stderr)
            self.assertFalse(blocked_output.exists())
            for path, contents in source_files.items():
                self.assertEqual(path.read_bytes(), contents)

    def test_generation_is_independent_of_archived_liquid_derivatives(self):
        key = (1, 2)
        points = {(2, 3)}
        root = root_asset({(0, 0): [layer(WATER, points, depths=bytes(81))]})
        poison_root = root_asset({(0, 0): [layer(WATER, points, depths=b"\xff" * 81)]})
        poison_lod = lod_asset(literal_mlld(b"\xff" * SAMPLES, b"\xff" * (SAMPLES // 8)),
                              liquid_patch((32, 32, 80, 80), SECOND_WATER, 30.0, 60.0),
                              struct.pack("<4e", 2.5, -1.5, 9.0, 55.0) * (132 ** 2))
        control = decode_tile(*key, root, lod_asset())
        poisoned = decode_tile(*key, poison_root, poison_lod)
        self.assertNotEqual(control.cells[(2, 3)][0].depths, poisoned.cells[(2, 3)][0].depths)
        self.assertNotEqual(control.lod_chunks, poisoned.lod_chunks)
        spec = edit_spec(terrain=[terrain_edit(key, 5, 7, 5.0)],
                         liquids=[{"tile": list(key), "layer": 0, "height_delta": -1.0}])
        fresh = generate_authored(apply_edits({key: control}, spec)[key], {})
        self.assertEqual(fresh, generate_authored(apply_edits({key: poisoned}, spec)[key], {}))
        self.assertEqual(fresh["depth"]["mlld_visible_cell_count"], 1)
        self.assertEqual(fresh["shoreline"]["seed_count"], 1)
        self.assertEqual(fresh["surface"]["height_words"][5 * 132 + 4], 0x4200)
        self.assertNotIn("stock_layout_replay", fresh["patches"])

    def test_unsupported_authored_profile_has_no_generated_payloads(self):
        key = (1, 2)
        unknown = (1240, 65530)
        source = decode_tile(*key, root_asset({(0, 0): [layer(unknown, {(2, 3)})]}), lod_asset())
        tile = apply_edits({key: source}, edit_spec(terrain=[terrain_edit(key, 5, 7, -2.0)]))[key]
        result = generate_authored(tile, {})
        self.assertEqual(result["depth"]["status"], "unsupported_liquid_profile")
        self.assertNotIn("mlld_hex", result["depth"])
        self.assertEqual(result["surface"]["height_words"], [])
        self.assertEqual(result["patches"]["candidate"]["records"], [])
        self.assertFalse(result["ready_for_native_write"])


def verify_reference_corpus(directory):
    manifest = json.loads(MANIFEST.read_text(encoding="utf-8"))
    tiles = {(entry["x"], entry["y"]): entry for entry in manifest["tiles"]}
    case = unittest.TestCase()
    case.assertEqual(len(tiles), 34)
    case.assertEqual(sum("pbr" in entry["kinds"] for entry in tiles.values()), 28)
    case.assertEqual(sum("dry" in entry["kinds"] for entry in tiles.values()), 3)
    case.assertEqual(sum("legacy-liquid-mesh" in entry["kinds"] for entry in tiles.values()), 3)
    with tempfile.TemporaryDirectory() as temporary:
        output = Path(temporary) / "analysis.json"
        result = run_cli("analyze", "--assets", directory, "--manifest", MANIFEST, "--terrain-lod", "--json", output)
        case.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        report = json.loads(output.read_text(encoding="utf-8"))
    case.assertEqual((report["product"], report["build"], report["map"]), ("wowf", "1.60.1.71037", "Azeroth"))
    rows = {(tile["x"], tile["y"]): tile for tile in report["tiles"]}
    case.assertEqual(rows.keys(), tiles.keys())
    wet = [row for row in rows.values() if row["depth"]["status"] != "dry"]
    case.assertEqual(len(wet), 31)
    case.assertTrue(all(row["depth"]["raw_mlld_equal"] for row in wet))
    case.assertTrue(all(row["depth"]["depth_mismatches"] == row["depth"]["visibility_mismatches"] == 0
                        for row in wet))
    attributes = [row["depth"]["attributes"] for row in wet]
    case.assertEqual(sum(mask["authored_chunks"] for mask in attributes), 1373)
    case.assertEqual(sum(mask["wet_chunks_without_attributes"] for mask in attributes), 849)
    case.assertTrue(all(mask["status"] == "matched" and not mask["record_mismatches"] for mask in attributes))
    depths = [row["depth"]["mh2o_vertex_depth"] for row in wet]
    case.assertEqual(sum(item["ocean_samples"] for item in depths), 95823)
    case.assertEqual(sum(item["non_ocean_samples"] for item in depths), 92745)
    case.assertTrue(all(not item["ocean_mismatches"] and not item["non_ocean_mismatches"] for item in depths))

    masd_depth = [row["surface"]["depth_from_root"] for row in wet]
    case.assertEqual(sum(item["active_compared"] for item in masd_depth), 122209)
    case.assertEqual(sum(item["active_matches"] for item in masd_depth), 122203)
    case.assertEqual(sum(item["outside_active_matches"] for item in masd_depth), 406939)
    case.assertEqual(sum(item["halfway_differences"] for item in masd_depth), 6)
    precision = [row["surface"]["depth_word_diagnostics"] for row in wet]
    case.assertEqual(sum(item["mcvt_interval_tested"] for item in precision), 6)
    case.assertEqual(sum(item["mcvt_interval_compatible"] for item in precision), 6)

    pbr = [row["patches"] for row in rows.values() if "pbr" in row["kinds"]]
    case.assertEqual(sum(patch["records"] for patch in pbr), 169)
    case.assertEqual(sum(patch["matched_surface_bounds"] for patch in pbr), 169)
    case.assertEqual(sum(patch["candidate_exact_geometry"] for patch in pbr), 22)
    case.assertTrue(all(not patch["missing_cells"] and not patch["foreign_cells"] for patch in pbr))
    surface_ties = [row["surface"]["nearest_active_differences"]
                    for row in rows.values() if "pbr" in row["kinds"]]
    case.assertEqual(sum(item["outside_active_differences"] for item in surface_ties), 183)
    case.assertEqual(sum(item["other_equally_near_height"] for item in surface_ties), 98)
    case.assertEqual(sum(item["apron_differences"] for item in surface_ties), 18)

    for coordinates, seed_count, wet_samples in (((31, 26), 252, 5892), ((32, 26), 282, 4746)):
        shore = rows[coordinates]["shoreline"]
        case.assertEqual(shore["stock_seed_count"], seed_count)
        case.assertEqual(shore["derived_seed_count"], seed_count)
        case.assertEqual(shore["unknown_source_cells"], 0)
        case.assertEqual(shore["seed_classification"]["seed_matches"], 132 * 132)
        surface = rows[coordinates]["surface"]["highest_active_nw"]
        case.assertEqual((surface["active_compared"], surface["active_matches"]), (wet_samples, wet_samples))
    case.assertTrue(all(rows[coordinates]["legacy_mesh_records"]
                        for coordinates in ((33, 46), (34, 46), (35, 47))))
    case.assertEqual(len(report["seams"]), 78)
    near_shore = next(edge for edge in report["seams"] if edge["tile"] == [31, 26] and edge["peer"] == [32, 26])
    case.assertEqual(near_shore["masd"]["samples"], 528)
    case.assertEqual(near_shore["masd"]["channels_matching_bits"],
                     {"distance": 107, "direction": 103, "depth": 528, "surface": 512})
    case.assertEqual((near_shore["mh2o"]["depth_matches"], near_shore["mh2o"]["height_matches"]), (72, 72))

    coverage = [row["terrain_lod"] for row in rows.values()]
    case.assertTrue(all(tile["status"] == "measured" and tile["orientation"]["selected"] == "YOuter/ZeroCorner"
                        for tile in coverage))
    for level, (different, bracketed, constant, skirt_cells) in enumerate(zip(
            (14320, 7075, 3610, 394), (14181, 6916, 3479, 363), (6198, 3355, 1824, 234), (3859, 3859, 3859, 0))):
        levels = [tile["levels"][level] for tile in coverage]
        centers = [item["center_comparison"] for item in levels]
        case.assertEqual(sum(item["compared"] for item in centers), 116585)
        case.assertTrue(all(not item["without_terrain_face"] and not item["with_conflicting_face_heights"]
                            for item in centers))
        case.assertEqual(sum(item["only_root_below_liquid"] + item["only_lod_below_liquid"] for item in centers), different)
        case.assertEqual(sum(item["opposite_sides_of_corner_height_range"] for item in centers), bracketed)
        case.assertEqual(sum(item["datum_disagreements_within_corner_height_range"] for item in centers),
                         different - bracketed)
        case.assertEqual(sum(item["datum_disagreements_at_constant_height"] for item in centers), constant)
        case.assertEqual(sum(item["skirt_projection"]["distinct_touched_liquid_cells"] for item in levels), skirt_cells)
    print("Authenticated 34 Forever 71037 ROOT/LOD pairs and verified liquid reference results")


def verify_holdout_corpus(directory):
    from inspect_forever_liquid import load_corpus, read_wdt, wdt_present_tiles

    case = unittest.TestCase()
    manifest, _, tiles = load_corpus(directory, MANIFEST.with_name("forever-liquid-holdout-71037.json"))
    baseline = json.loads(MANIFEST.read_text(encoding="utf-8"))
    baseline_tiles = {(entry["x"], entry["y"]) for entry in baseline["tiles"]}
    present = wdt_present_tiles(read_wdt(directory, manifest))
    case.assertEqual(len(present), 736)
    case.assertTrue(set(tiles) < present and baseline_tiles < present)
    case.assertTrue(set(tiles).isdisjoint(baseline_tiles))
    case.assertTrue(all(layer.heights is not None and layer.depths is not None
                        for tile in tiles.values() for layer in tile.layers))
    case.assertEqual((len(tiles), sum(bool(tile.patches) for tile in tiles.values())), (41, 36))
    case.assertEqual(sum(len(tile.cells) for tile in tiles.values()), 154586)
    case.assertEqual(sum(len(tile.patches) for tile in tiles.values()), 238)
    case.assertEqual(sum(len(layers) > 1 for tile in tiles.values() for layers in tile.cells.values()), 7149)
    case.assertEqual(sum(any(max(layer.heights) - min(layer.heights) > 0.05 for layer in layers)
                         for tile in tiles.values() for layers in tile.cells.values()), 800)
    case.assertEqual([sum(sample.distance == 0 for sample in tiles[key].masd)
                      for key in ((29, 25), (32, 38), (40, 27))], [0, 25, 14])
    case.assertEqual([len(tiles[key].patches) for key in ((30, 50), (30, 51), (34, 38))], [33, 34, 43])
    for dx, dy, expected in ((1, 0, 21), (0, 1, 23), (1, 1, 13), (1, -1, 11)):
        case.assertEqual(sum((x + dx, y + dy) in tiles for x, y in tiles), expected)
    case.assertEqual(sum(all(key in tiles for key in ((x + 1, y), (x, y + 1), (x + 1, y + 1)))
                         for x, y in tiles), 11)
    wet = [tile for tile in tiles.values() if tile.cells]
    comparisons = [depth.analyze(tile, tiles) for tile in wet]
    case.assertTrue(all(item["raw_mlld_equal"] and item["attributes"]["record_mismatches"] == 0
                        for item in comparisons))
    samples = [item["mh2o_vertex_depth"] for item in comparisons]
    for field, count in (("referenced_samples", 211146), ("referenced_mismatches", 0),
                         ("unreferenced_samples", 49836), ("unreferenced_mismatches", 63),
                         ("unreferenced_stock_nonzero", 18)):
        case.assertEqual(sum(item[field] for item in samples), count, field)
    print("Authenticated 41 independent Forever 71037 ROOT/LOD pairs and verified holdout geometry and depth")


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--corpus":
        verify_reference_corpus(Path(sys.argv[2]))
    elif len(sys.argv) == 3 and sys.argv[1] == "--holdout":
        verify_holdout_corpus(Path(sys.argv[2]))
    else:
        unittest.main()

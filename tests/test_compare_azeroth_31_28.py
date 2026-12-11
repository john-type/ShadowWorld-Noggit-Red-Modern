"""Exercise the export comparator with synthetic chunks and no client assets."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))
from compare_azeroth_31_28 import COLLISION_FDID, COLLISION_UID, FILES, ROOT, TILE_INDEX


def chunk(tag, data):
    return struct.pack("<4sI", tag.encode("ascii")[::-1], len(data)) + data


MVER = chunk("MVER", struct.pack("<I", 18))
CANARY = struct.pack("<II6f2H", COLLISION_FDID, COLLISION_UID, 1, 2, 3, -10, 0, 0, 1024, 64)
MODEL = struct.pack("<II6f2H", 111111, 654321, 4, 5, 6, 0, 0, 0, 1024, 64)
WMO = struct.pack("<II12f4H", 222222, 123456, 3, 0, 1, 0, 0, 0, 2, -1, 0, 4, 1, 2, 8, 0, 1, 1024)
COLOR = bytes((64, 96, 127, 12)) * 145
NORMAL = bytes(435) + bytes(range(1, 14))
ALPHA = bytes((32,)) * 4096


def wdl_asset(first_maoe=True, first_maho=True):
    table = bytearray(4096 * 4)
    output = bytearray()
    for position in (TILE_INDEX, TILE_INDEX + 1):
        struct.pack_into("<I", table, position * 4, len(MVER) + 8 + len(table) + len(output))
        output.extend(chunk("MARE", bytes(1090)))
        if first_maoe or position != TILE_INDEX:
            output.extend(chunk("MAOE", b"\x0f" * 32))
        if first_maho or position != TILE_INDEX:
            output.extend(chunk("MAHO", bytes(32)))
    return MVER + chunk("MAOF", table) + output


def root_cell(x, y, normals=NORMAL, color=COLOR, selectors=0, stale_sound=False):
    header = bytearray(128)
    struct.pack_into("<3I", header, 0, 0x10000, x, y)
    header[64] = selectors
    heights = chunk("MCVT", bytes(580))
    colors = chunk("MCCV", color)
    parts = heights + colors + chunk("MCNR", normals)
    struct.pack_into("<I", header, 116, 136 + len(heights))
    struct.pack_into("<I", header, 88, 136 + len(parts) + (13 if stale_sound else 0))
    return chunk("MCNK", header + parts + chunk("MCSE", b""))


def root_asset(**first_cell):
    return (MVER + chunk("MHDR", bytes(64)) + root_cell(0, 0, **first_cell)
            + b"".join(root_cell(i % 16, i // 16) for i in range(1, 256)))


def tex_cell(alpha=ALPHA, flags=0x100, start=0):
    layers = struct.pack("<8I", 0, 0, 0, 0, 1, flags, start, 11)
    return chunk("MCNK", chunk("MCLY", layers) + chunk("MCAL", alpha))


def tex_asset(first=None):
    cell = tex_cell()
    first = first if first is not None else cell
    return MVER + chunk("MDID", struct.pack("<2I", 1001, 1002)) + first + cell * 255


def primary_asset(models=(CANARY, MODEL), canary_index=0, canary_chunks=4, wmo=WMO):
    parts = []
    for i in range(256):
        inner = b""
        if i < canary_chunks:
            inner += chunk("MCRD", struct.pack("<I", canary_index))
        elif i == 4:
            inner += chunk("MCRD", struct.pack("<I", 1 - canary_index))
        if i == 8:
            inner += chunk("MCRW", struct.pack("<I", 0))
        parts.append(chunk("MCNK", inner))
    return MVER + chunk("MDDF", b"".join(models)) + chunk("MODF", wmo) + b"".join(parts)


def lod_asset(models=(CANARY, MODEL), extents=(bytes(28), b"\x01" * 28)):
    return (MVER + chunk("MLFD", struct.pack("<12I", 0, 0, 0, 0, 0, len(models), 0, 0, 0, 0, 0, 0))
            + chunk("MLDD", b"".join(models)) + chunk("MLDX", b"".join(extents)))


class CompareAzerothTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.original = Path(directory.name, "original")
        self.saved = Path(directory.name, "saved", "World", "Maps", "Azeroth")
        self.original.mkdir()
        self.saved.mkdir(parents=True)

        main = bytearray(4096 * 8)
        maid = bytearray(4096 * 32)
        mphd = struct.pack("<8I", 0, 0, 0, 0, 0, 0, 775970, 0)
        struct.pack_into("<2I", main, TILE_INDEX * 8, 1, 0)
        struct.pack_into("<I", maid, TILE_INDEX * 32, 777727)
        self.wdt = MVER + chunk("MPHD", mphd) + chunk("MAIN", main) + chunk("MAID", maid)
        parts = {
            "Azeroth.wdt": self.wdt + chunk("MAI2", bytes(4096 * 32)),
            "Azeroth.wdl": wdl_asset(),
            ROOT: root_asset(),
            "Azeroth_31_28_tex0.adt": tex_asset(),
            "Azeroth_31_28_obj0.adt": primary_asset(),
            "Azeroth_31_28_obj1.adt": lod_asset(),
        }
        for name, _ in FILES:
            data = parts.get(name, MVER)
            (self.original / name).write_bytes(data)
            self.replace(name, data)

    def replace(self, filename, data):
        (self.saved / filename.lower()).write_bytes(data)

    def compare(self, status):
        result = subprocess.run(
            [sys.executable, "-B", str(TOOLS / "compare_azeroth_31_28.py"),
             str(self.original), str(self.saved.parents[2])],
            capture_output=True, text=True, check=False,
        )
        self.assertEqual(result.returncode, status, result.stdout + result.stderr)
        return result.stdout

    def test_identical_files_and_tile_references(self):
        output = self.compare(0)
        self.assertEqual(output.count("BYTE IDENTICAL"), len(FILES))
        self.assertIn("MAIN flags=0x1, asyncID=0; MAID 777727", output)
        self.assertIn("MPHD WDL FileDataID=775970", output)
        self.assertIn("MAOF: 2 -> 2 valid indexed tiles", output)
        self.assertIn("4 -> 4 chunk reference(s)", output)

    def test_missing_mai2_and_changed_placement(self):
        self.replace("Azeroth.wdt", self.wdt)
        self.replace("Azeroth_31_28_obj0.adt", primary_asset(wmo=bytes((223,)) + WMO[1:]))
        output = self.compare(1)
        self.assertIn("MAI2 references: missing in saved", output)
        self.assertIn("MAI2: 1 changed chunk(s)", output)
        self.assertIn("MODF by UID: 0 added, 0 removed, 1 edited", output)

    def test_wdt_reports_topology_and_reference_changes_separately(self):
        changed = bytearray(self.wdt)
        main_row = len(MVER) + 8 + 32 + 8 + (TILE_INDEX + 1) * 8
        maid_row = len(MVER) + 8 + 32 + 8 + 4096 * 8 + 8 + TILE_INDEX * 32
        struct.pack_into("<I", changed, main_row, 1)
        struct.pack_into("<I", changed, maid_row, 42)
        self.replace("Azeroth.wdt", changed + chunk("MAI2", bytes(4096 * 32)))
        output = self.compare(1)
        self.assertIn("MAIN topology: 1 tile presence change(s)", output)
        self.assertIn("MAID references: 1 tile row(s) changed", output)
        self.assertIn("MAI2 references: byte identical", output)

    def test_wdl_reindexes_insertion_and_reports_maoe_loss(self):
        (self.original / "Azeroth.wdl").write_bytes(wdl_asset(first_maho=False))
        self.replace("Azeroth.wdl", wdl_asset(first_maoe=False))
        output = self.compare(1)
        self.assertIn("MAOF: 2 -> 2 valid indexed tiles", output)
        self.assertIn("MAOE: 1 changed shared tile(s), 0 outside 31,28, 1 lost record(s)", output)
        self.assertIn("MAHO: 1 changed shared tile(s), 0 outside 31,28, 0 lost record(s)", output)

    def test_wdl_reports_changes_outside_requested_tile(self):
        self.replace("Azeroth.wdl", wdl_asset()[:-1] + b"\x80")
        output = self.compare(1)
        self.assertIn("MAHO: 1 changed shared tile(s), 1 outside 31,28, 0 lost record(s)", output)

    def test_wdl_detects_bad_offsets_and_trailing_allocation(self):
        bad = bytearray(wdl_asset())
        first = struct.unpack_from("<I", bad, len(MVER) + 8 + TILE_INDEX * 4)[0]
        struct.pack_into("<I", bad, len(MVER) + 8 + (TILE_INDEX + 1) * 4, first)
        self.replace("Azeroth.wdl", bad + bytes(128))
        output = self.compare(2)
        self.assertIn("invalid or shared MARE offset", output)
        self.assertIn("unindexed or misplaced MARE/MAOE/MAHO", output)
        self.assertIn("WDL final length", output)

    def test_root_reports_native_tail_rgba_and_selector_loss(self):
        color = COLOR[:3] + b"\x00" + COLOR[4:]
        self.replace(ROOT, root_asset(normals=NORMAL[:-13], color=color, selectors=3, stale_sound=True))
        output = self.compare(2)
        self.assertIn("0 normal vector payload(s) changed; 1 tail(s) changed", output)
        self.assertIn("1 MCNK(s) with a changed fourth channel", output)
        self.assertIn("1 two-bit cell(s) changed", output)
        self.assertIn("MCSE MCNK header offset does not resolve", output)

    def test_reencoded_alpha_is_byte_different_and_semantically_equal(self):
        # The same coverage, using a combination of fill and copy runs.
        rle = bytes((255, 32)) * 32 + bytes((32,)) + bytes((32,)) * 32
        self.replace("Azeroth_31_28_tex0.adt", tex_asset(tex_cell(rle, flags=0x300)))
        output = self.compare(1)
        self.assertIn("Decoded MCAL: 256 identical alpha layer(s), 0 changed alpha layer(s)", output)
        self.replace("Azeroth_31_28_tex0.adt", tex_asset(tex_cell(ALPHA[:-1] + b"\x2a")))
        self.assertIn("255 identical alpha layer(s), 1 changed alpha layer(s)", self.compare(1))

    def test_invalid_alpha_does_not_pass(self):
        self.replace("Azeroth_31_28_tex0.adt", tex_asset(tex_cell(b"\xff", flags=0x300)))
        self.assertIn("invalid compressed MCAL run", self.compare(2))
        self.replace("Azeroth_31_28_tex0.adt", tex_asset(tex_cell(ALPHA, start=1)))
        self.assertIn("MCAL alpha offsets do not partition its payload", self.compare(2))

    def test_reordered_records_resolve_to_same_uid_and_lod_extent(self):
        equivalent = CANARY[:20] + struct.pack("<f", 350) + CANARY[24:]
        self.replace("Azeroth_31_28_obj0.adt", primary_asset(models=(MODEL, equivalent), canary_index=1))
        self.replace("Azeroth_31_28_obj1.adt", lod_asset(models=(MODEL, equivalent), extents=(b"\x01" * 28, bytes(28))))
        output = self.compare(1)
        self.assertIn("MDDF by UID: 0 added, 0 removed, 0 edited, 1 equivalent rotation encoding(s)", output)
        self.assertIn("MDDF unchanged UIDs: 0 with changed chunk memberships", output)
        self.assertIn("MLDD unchanged UIDs: 0 with changed LOD extents", output)

    def test_lost_collision_membership_and_misassociated_lod_extent(self):
        self.replace("Azeroth_31_28_obj0.adt", primary_asset(canary_chunks=3))
        self.replace("Azeroth_31_28_obj1.adt", lod_asset(models=(MODEL, CANARY)))
        output = self.compare(1)
        self.assertIn("4 -> 3 chunk reference(s); missing original chunks [(3, 0)]", output)
        self.assertIn("MLDD unchanged UIDs: 2 with changed LOD extents", output)

    def test_wmo_bounds_change_is_separate_from_placement_edit(self):
        bounds_only = WMO[:32] + struct.pack("<f", 1) + WMO[36:]
        self.replace("Azeroth_31_28_obj0.adt", primary_asset(wmo=bounds_only))
        output = self.compare(1)
        self.assertIn("MODF by UID: 0 added, 0 removed, 0 edited, 0 equivalent rotation encoding(s)", output)
        self.assertIn("MODF: 1 shared UID(s) with changed embedded bounds", output)

    def test_out_of_range_chunk_index_is_malformed(self):
        self.replace("Azeroth_31_28_obj0.adt", primary_asset(canary_index=2, canary_chunks=256))
        self.assertIn("out-of-range MCRD row", self.compare(2))

    def test_inconsistent_lod_extent_count_is_malformed(self):
        self.replace("Azeroth_31_28_obj1.adt", lod_asset(extents=(bytes(28),)))
        self.assertIn("invalid or missing MLDX chunk", self.compare(2))

    def test_missing_and_malformed_inputs(self):
        (self.saved / "azeroth_31_28_lod.adt").unlink()
        self.replace("Azeroth.wdl", MVER[:-1])
        output = self.compare(2)
        self.assertEqual(output.count("INCOMPLETE:"), 2)
        self.assertIn("exceeds its container", output)

    def test_wrong_version_is_rejected(self):
        self.replace("Azeroth.wdl", chunk("MVER", struct.pack("<I", 17)))
        self.assertIn("expected a single MVER chunk with version 18", self.compare(2))


if __name__ == "__main__":
    unittest.main()

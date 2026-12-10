"""Exercise the export comparator with synthetic chunks and no client assets."""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))
from compare_azeroth_31_28 import FILES, ROOT, TILE_INDEX


def chunk(tag, data):
    return struct.pack("<4sI", tag.encode("ascii")[::-1], len(data)) + data


MVER = chunk("MVER", struct.pack("<I", 18))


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
        struct.pack_into("<2I", main, TILE_INDEX * 8, 1, 0)
        struct.pack_into("<I", maid, TILE_INDEX * 32, 777727)
        self.wdt = MVER + chunk("MAIN", main) + chunk("MAID", maid)
        parts = {
            "Azeroth.wdt": self.wdt + chunk("MAI2", bytes(4096 * 32)),
            ROOT: MVER + chunk("MCNK", bytes(128) + chunk("MCVT", bytes(4))) * 256,
            "Azeroth_31_28_tex0.adt": MVER + chunk("MCNK", chunk("MCLY", bytes(16))) * 256,
            "Azeroth_31_28_obj0.adt": MVER + chunk("MODF", bytes(64)),
        }
        for name, _ in FILES:
            data = parts.get(name, MVER)
            (self.original / name).write_bytes(data)
            (self.saved / name.lower()).write_bytes(data)

    def compare(self):
        return subprocess.run(
            [sys.executable, "-B", str(TOOLS / "compare_azeroth_31_28.py"),
             str(self.original), str(self.saved.parents[2])],
            capture_output=True, text=True, check=False,
        )

    def test_identical_files_and_tile_references(self):
        result = self.compare()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout.count("BYTE IDENTICAL"), len(FILES))
        self.assertIn("MAIN flags=0x1, asyncID=0; MAID 777727", result.stdout)

    def test_missing_mai2_and_changed_placement(self):
        (self.saved / "azeroth.wdt").write_bytes(self.wdt)
        (self.saved / "azeroth_31_28_obj0.adt").write_bytes(MVER + chunk("MODF", b"\x01" + bytes(63)))
        result = self.compare()
        self.assertEqual(result.returncode, 1)
        self.assertIn("MAI2: 1 changed chunk(s)", result.stdout)
        self.assertIn("MODF: 1 removed/changed, 1 added/changed", result.stdout)

    def test_missing_and_malformed_inputs(self):
        (self.saved / "azeroth_31_28_lod.adt").unlink()
        (self.saved / "azeroth.wdl").write_bytes(MVER[:-1])
        result = self.compare()
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout.count("INCOMPLETE:"), 2)
        self.assertIn("exceeds its container", result.stdout)

    def test_wrong_version_is_rejected(self):
        (self.saved / "azeroth.wdl").write_bytes(chunk("MVER", struct.pack("<I", 17)))
        result = self.compare()
        self.assertEqual(result.returncode, 2)
        self.assertIn("expected a single MVER chunk with version 18", result.stdout)


if __name__ == "__main__":
    unittest.main()

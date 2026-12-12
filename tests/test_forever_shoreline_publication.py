"""Test the pinned publication contract without committing client data."""

from copy import deepcopy
from hashlib import md5, sha256
from pathlib import Path
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "tools"))
from verify_forever_shoreline_publication import (
    FIXTURE_PATH, PLAN, RECEIPT_PATH, load_json, text_digest, verify_files, verify_metadata,
)


class PublicationPlanTests(unittest.TestCase):
    def setUp(self):
        self.plan = load_json(PLAN.read_bytes())
        self.fixture = FIXTURE_PATH.read_bytes()
        self.receipt = RECEIPT_PATH.read_bytes()

    def test_plan_matches_preserved_records(self):
        verify_metadata(self.plan, self.fixture, self.receipt)
        verify_metadata(self.plan, self.fixture.replace(b"\n", b"\r\n"), self.receipt.replace(b"\n", b"\r\n"))

    def test_required_metadata_cannot_be_weakened(self):
        for path, value in ((["target", "build"], "1.60.1.71346"), (["formatVersion"], True),
                            (["validation", "native_exact"], True),
                            (["replacements", 1, "fileDataID"], 777717),
                            (["replacements", 0, "modified", "file"], "azeroth_31_26_lod.adt"),
                            (["dependencies", 0, "fileDataID"], 777717),
                            (["activation", "replacementMode"], "individual"),
                            (["effectiveResolutionChecks", 2, "replacements"], "modified"),
                            (["rollback", "captureBeforeFirstMutation", "recordPreviouslyAbsentState"], False),
                            (["rollback", "requiredOnClientAcceptanceFailureOrAbort"], False),
                            (["rollback", "restore", "createdState"], "leave")):
            with self.subTest(path=path):
                plan = deepcopy(self.plan)
                parent = plan
                for key in path[:-1]:
                    parent = parent[key]
                parent[path[-1]] = value
                with self.assertRaises(ValueError):
                    verify_metadata(plan, self.fixture, self.receipt)

    def test_duplicate_json_fields_and_receipt_drift_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "Duplicate JSON"):
            load_json(b'{"product":"wowf","product":"wow"}')
        with self.assertRaisesRegex(ValueError, "receipt identity"):
            verify_metadata(self.plan, self.fixture, self.receipt + b" ")

    def test_preflight_detects_missing_mixed_and_tampered_assets(self):
        def record(name, payload):
            return {"file": name, "size": len(payload), "sha256": sha256(payload).hexdigest(),
                    "cascContentKey": md5(payload, usedforsecurity=False).hexdigest()}

        with tempfile.TemporaryDirectory() as temporary:
            stock, candidate = (Path(temporary) / name for name in ("stock", "candidate"))
            stock.mkdir()
            candidate.mkdir()
            plan = {"replacements": [], "dependencies": [], "provenance": {}}
            for name, versions in (("root.adt", (b"old root", b"new root")), ("lod.adt", (b"old lod", b"new lod"))):
                original, modified = versions
                (stock / name).write_bytes(original)
                (candidate / name).write_bytes(modified)
                plan["replacements"].append({"original": record(name, original), "modified": record(name, modified)})
            (stock / "world.wdt").write_bytes(b"unchanged")
            plan["dependencies"].append({"expected": record("world.wdt", b"unchanged")})
            receipt = b"{}\n"
            (candidate / "comparison.json").write_bytes(receipt)
            plan["provenance"]["comparisonReceipt"] = {"file": "comparison.json", "sha256Utf8Lf": text_digest(receipt)}
            verify_files(plan, stock, candidate)
            (candidate / "lod.adt").unlink()
            with self.assertRaises(FileNotFoundError):
                verify_files(plan, stock, candidate)
            for payload in (b"old lod", b"new loD"):
                (candidate / "lod.adt").write_bytes(payload)
                with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                    verify_files(plan, stock, candidate)
            (candidate / "lod.adt").write_bytes(b"new lod")
            (stock / "world.wdt").write_bytes(b"Unchanged")
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                verify_files(plan, stock, candidate)


if __name__ == "__main__":
    unittest.main()
